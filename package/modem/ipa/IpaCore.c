/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Forked from the sdx70 port's transport/QcomSdx70Mpss.cpp (IPA part) and ipa/QcomIpaWan.inc/.h; order and register use are theirs,
 * v5.2 values from AmethystIpaV52.h. Every wait is bounded. */
#include "IpaCore.h"
#include "upstream/QcomIpaNotify.h"
#include "upstream/QcomIpaStats.h"

static uint32_t rd(struct aipa *a, unsigned w, uint32_t at) { return a->ops.read(a->ops.context, w, at); }
static void wr(struct aipa *a, unsigned w, uint32_t at, uint32_t v) { a->ops.write(a->ops.context, w, at, v); }
static uint32_t gsi(struct aipa *a, uint32_t at) { return rd(a, AipaWinGsi, at); }
static uint32_t *words(struct aipa *a, uint32_t at) { return (uint32_t *)(void *)(a->arena + at); }
static void sync(struct aipa *a, uint32_t at, uint32_t bytes) { a->ops.sync(a->ops.context, a->arena + at, bytes); }
static int bad(struct aipa *a, uint32_t at, uint32_t want, uint32_t got, int error)
{
    a->detail[0] = at; a->detail[1] = want; a->detail[2] = got;
    return error;
}
static int check(struct aipa *a, unsigned w, uint32_t at, uint32_t value) /* write and read back */
{
    wr(a, w, at, value);
    const uint32_t got = rd(a, w, at);
    return got == value ? 0 : bad(a, at, value, got, AipaHardware);
}

/* ---- SMMU ---- */
static uint32_t smmu_read(void *c, uint32_t at) { return rd(c, AipaWinSmmu, at); }
static void smmu_write(void *c, uint32_t at, uint32_t v) { wr(c, AipaWinSmmu, at, v); }
static int io_read32(void *c, size_t at, uint32_t *v) { *v = rd(c, AipaWinSmmu, (uint32_t)at); return 0; }
static int io_write32(void *c, size_t at, uint32_t v) { wr(c, AipaWinSmmu, (uint32_t)at, v); return 0; }
static int io_read64(void *c, size_t at, uint64_t *v) { struct aipa *a = c; *v = a->ops.read64(a->ops.context, AipaWinSmmu, (uint32_t)at); return 0; }
static int io_write64(void *c, size_t at, uint64_t v) { struct aipa *a = c; a->ops.write64(a->ops.context, AipaWinSmmu, (uint32_t)at, v); return 0; }
static int io_barrier(void *c) { (void)c; return 0; } /* ops.write completes before it returns */
static ArmSmmu4KIo context_io(struct aipa *a)
{
    const ArmSmmu4KIo io = { a, AIPA_SMMU_SIZE, io_read32, io_read64, io_write32, io_write64, io_barrier };
    return io;
}
/* The bank still holds our image, no fault is pending, the stream still points at it. */
static int healthy(struct aipa *a)
{
    ArmSmmu4KProgramResult r;
    const ArmSmmu4KIo io = context_io(a);
    const int rc = ArmSmmu4KObserveOwnedContext(&io, a->domain.bank, &a->bank_config, &r);
    if (rc) return bad(a, 0x58, (uint32_t)rc, r.fault_status, AipaHardware);
    const uint32_t smr = rd(a, AipaWinSmmu, 0x800u + 4u * a->domain.slot), s2cr = rd(a, AipaWinSmmu, 0xc00u + 4u * a->domain.slot);
    if (a->domain.routed && (smr != (0x80000000u | AIPA_SID_AP) || s2cr != a->domain.bank)) return bad(a, 0x800, s2cr, smr, AipaHardware);
    return 0;
}
static int start_smmu(struct aipa *a)
{
    const struct aipa_smmu_io io = { a, smmu_read, smmu_write };
    ArmSmmu4KRange range[3];
    int rc = aipa_smmu_pick(&io, &a->domain);
    if (rc) return rc;
    const unsigned bits = aipa_smmu_output_bits(a->domain.id2);
    if (aipa_smmu_ranges(range, bits, a->arena_pa, AIPA_ARENA, a->smem_pa)) return AipaArgument;
    for (size_t i = 0; i < AIPA_DMA_BYTES; ++i) a->arena[i] = 0;
    const ArmSmmu4KConfig config = { 32, bits, a->arena_pa + AIPA_ARENA, AIPA_ARENA / 4096 + 32 };
    a->table_config = config;
    if (ArmSmmu4KBuild(&a->table_config, range, 3, (uint64_t *)(void *)(a->arena + AIPA_ARENA), AIPA_PAGE_TABLES, &a->table_result))
        return AipaArgument;
    const ArmSmmu4KContextConfig context = { &a->table_config, 0, &a->table_result, 0, a->domain.id0, a->domain.id2, a->domain.asid, 0, 0, 0, 0 };
    a->bank_config = context;
    a->ops.sync(a->ops.context, a->arena, AIPA_DMA_BYTES);
    if (marble_ipa_stats_init(a->smem, AIPA_SMEM_SIZE)) return bad(a, 0, 0, a->smem[0], AipaRefused);
    /* The caller holds the stream table's lock (IpaCore.h); firmware could still have changed it: look again right before the first write. */
    struct aipa_smmu_domain again;
    if (aipa_smmu_pick(&io, &again) || again.bank != a->domain.bank || again.slot != a->domain.slot || again.asid != a->domain.asid)
        return AipaRefused;
    ArmSmmu4KProgramResult result;
    const ArmSmmu4KIo registers = context_io(a);
    if ((rc = ArmSmmu4KProgramDisabledContext(&registers, a->domain.bank, &a->bank_config, 100000, &result)))
        return bad(a, result.phase, (uint32_t)rc, result.fault_status, AipaHardware);
    if ((rc = aipa_smmu_route(&io, &a->domain))) return rc;
    if ((rc = healthy(a))) aipa_smmu_unroute(&io, &a->domain);
    return rc;
}

/* ---- GSI ---- */
/* Issues a command for one channel or event ring and waits for its interrupt latch and the state. The interrupt type is masked for the
 * time, the latch is polled. */
static int gsi_command(struct aipa *a, int event, uint32_t id, uint32_t opcode, unsigned state)
{
    const uint32_t bit = 1u << id, type = event ? 2u : 1u, mask_at = event ? AgEvMask : AgChMask, clear = event ? AgEvClear : AgChClear;
    const uint32_t irq = event ? AgEvIrq : AgChIrq, context = event ? AIPA_EV_CTX(id) : AIPA_CH_CTX(id);
    const uint32_t types = gsi(a, AgTypeMask), mask = gsi(a, mask_at);
    unsigned now = 0;
    int rc = AipaTimeout;
    wr(a, AipaWinGsi, AgTypeMask, types & ~type);
    wr(a, AipaWinGsi, clear, bit);
    wr(a, AipaWinGsi, mask_at, mask | bit);
    wr(a, AipaWinGsi, event ? AgEvCmd : AgChCmd, opcode << 24 | id);
    for (unsigned i = 0; i < 500; ++i) {
        const uint32_t latched = gsi(a, irq) & bit;
        now = aipa_gsi_state(gsi(a, context));
        if (latched && now == state) { rc = 0; break; }
        a->ops.sleep_ms(a->ops.context, 1);
    }
    wr(a, AipaWinGsi, clear, bit);
    wr(a, AipaWinGsi, mask_at, mask);
    wr(a, AipaWinGsi, AgTypeMask, types);
    if (rc) return bad(a, context, state, now, rc);
    return gsi(a, AgGlobIrq) & 1u ? bad(a, AgErrorLog, 0, gsi(a, AgErrorLog), AipaHardware) : 0;
}
static int allocate(struct aipa *a, int event, const struct aipa_ring *r)
{
    const uint32_t id = event ? r->event : r->channel, at = event ? AIPA_EV_CTX(id) : AIPA_CH_CTX(id);
    const uint32_t *value = event ? r->completion : r->transfer;
    int rc = gsi_command(a, event, id, 0, 1);
    for (unsigned i = 0; !rc && i < 4; ++i) {
        const uint32_t mask = i ? UINT32_MAX : 0xff0000ffu; /* word 0 also holds the state */
        wr(a, AipaWinGsi, at + 4 * i, value[i]);
        const uint32_t got = gsi(a, at + 4 * i);
        if ((got & mask) != value[i]) rc = bad(a, at + 4 * i, value[i], got, AipaHardware);
    }
    return rc;
}
static int start_rings(struct aipa *a)
{
    const uint32_t channels = gsi(a, AgChannels) & 255u, events = gsi(a, AgEvents) & 255u;
    int rc = 0;
    if (!(gsi(a, AgStatus) & 1u)) return bad(a, AgStatus, 1, gsi(a, AgStatus), AipaUnsupported);
    for (unsigned i = 0; i < AipaRings; ++i) {
        if (aipa_ring(&a->ring[i], i, channels, events)) return bad(a, AgChannels, channels, events, AipaUnsupported);
        const unsigned busy = aipa_gsi_state(gsi(a, AIPA_CH_CTX(a->ring[i].channel))) | aipa_gsi_state(gsi(a, AIPA_EV_CTX(i)));
        if (busy) return bad(a, AIPA_CH_CTX(a->ring[i].channel), 0, busy, AipaRefused);
    }
    for (unsigned i = 0; i < AipaRings && !rc; ++i)
        if (!(rc = allocate(a, 1, &a->ring[i]))) rc = allocate(a, 0, &a->ring[i]);
    for (unsigned i = 0; i < AipaRings && !rc; ++i) {
        const struct aipa_ring *r = &a->ring[i];
        const uint32_t ev = AIPA_EV_CTX(r->event);
        wr(a, AipaWinGsi, AIPA_CH_CTX(r->channel) + 0x48, r->qos);
        wr(a, AipaWinGsi, ev + 0x20, 1u << 16); /* interrupt moderation: one event, no timer; nothing uses the interrupt */
        for (uint32_t o = 0x24; o <= 0x34; o += 4) wr(a, AipaWinGsi, ev + o, 0);
        wr(a, AipaWinGsi, AIPA_EV_DB(r->event) + 4, 0);
        wr(a, AipaWinGsi, AIPA_EV_DB(r->event), r->event_base + AIPA_RING_BYTES - 16);
    }
    return rc ? rc : healthy(a);
}

/* ---- commands ---- */
static uint32_t sram(struct aipa *a, uint32_t at) { return rd(a, AipaWinReg, AIPA_REG_SIZE + at); }
static int guards(struct aipa *a, int install)
{
    for (unsigned i = 0; i < AIPA_GUARDS; ++i)
        for (uint32_t at = aipa_guards[i] - 8u; at < aipa_guards[i]; at += 4) {
            if (install) wr(a, AipaWinReg, AIPA_REG_SIZE + at, AIPA_GUARD_WORD);
            if (sram(a, at) != AIPA_GUARD_WORD) return bad(a, at, AIPA_GUARD_WORD, sram(a, at), AipaHardware);
        }
    return 0;
}
static int command(struct aipa *a, unsigned slot, const struct aipa_command *c)
{
    const struct aipa_ring *r = &a->ring[AipaCmdTx];
    const uint32_t next = 16u * (slot + 1u), rp_at = AIPA_EV_CTX(r->event) + 0x10;
    if (aipa_command_tre(words(a, 0), AIPA_ARENA, slot, c)) return AipaArgument;
    sync(a, AIPA_AT_PAYLOAD + 32u * slot, 32);
    sync(a, 16u * slot, 16);
    wr(a, AipaWinGsi, AIPA_CH_DB(r->channel) + 4, 0);
    wr(a, AipaWinGsi, AIPA_CH_DB(r->channel), r->transfer_base + next);
    for (unsigned i = 0; i < 500 && gsi(a, rp_at) != r->event_base + next; ++i) a->ops.sleep_ms(a->ops.context, 1);
    int rc = healthy(a);
    if (rc) return rc;
    if (gsi(a, AgGlobIrq) & 1u) return bad(a, AgErrorLog, slot, gsi(a, AgErrorLog), AipaHardware);
    if (gsi(a, rp_at) != r->event_base + next) return bad(a, rp_at, r->event_base + next, gsi(a, rp_at), AipaTimeout);
    const uint32_t at = AIPA_RING_BYTES + 16u * slot, *ev = words(a, at);
    sync(a, at, 16);
    if (ev[0] != r->transfer_base + 16u * slot || ev[1] || ev[2] >> 24 != 2 || ev[3] >> 24 != r->channel) return bad(a, slot, ev[2], ev[0], AipaHardware);
    wr(a, AipaWinGsi, AIPA_EV_DB(r->event), r->event_base + 16u * slot);
    return guards(a, 0);
}
int aipa_identify(struct aipa *a)
{
    a->flavor = rd(a, AipaWinReg, AIPA_FLAVOR_0);
    a->shared = rd(a, AipaWinReg, AIPA_SHARED_MEM);
    return aipa_hw_valid(a->flavor, a->shared) ? 0 : bad(a, AIPA_FLAVOR_0, a->flavor, a->shared, AipaUnsupported);
}
static int start_command(struct aipa *a)
{
    static const uint8_t endpoint[] = { 0x08, 0x0c, 0x10, 0x14, 0x20, 0x24, 0x34, 0x38, 0x3c, 0x40 };
    int rc = aipa_identify(a);
    if (rc || (rc = guards(a, 1))) return rc;
    /* Timers: divider off, timestamp and granularity, divider on (Linux ipa_main.c's order). */
    const uint32_t divider = rd(a, AipaWinReg, AIPA_DIVIDER) & 0x1ffu;
    wr(a, AipaWinReg, AIPA_DIVIDER, divider ? divider : AIPA_XO_DIVISOR);
    if ((rc = check(a, AipaWinReg, AIPA_TIMESTAMP, AIPA_TIMESTAMP_VALUE)) || (rc = check(a, AipaWinReg, AIPA_GRANULARITY, AIPA_GRANULARITY_VALUE)) ||
        (rc = check(a, AipaWinReg, AIPA_DIVIDER, 1u << 31 | (divider ? divider : AIPA_XO_DIVISOR))))
        return rc;
    wr(a, AipaWinReg, AIPA_COMP_CFG, rd(a, AipaWinReg, AIPA_COMP_CFG) | AIPA_COMP_GSI_INORDER_DIS);
    wr(a, AipaWinReg, AIPA_QSB_WRITES, AIPA_QSB_LIMIT);
    wr(a, AipaWinReg, AIPA_QSB_READS, AIPA_QSB_LIMIT);
    wr(a, AipaWinReg, AIPA_IDLE_CFG, AIPA_IDLE_THRESHOLD);
    wr(a, AipaWinReg, AIPA_ROUTE, AIPA_ROUTE_DEFAULT);
    for (unsigned t = 0; t < 8 && !rc; ++t)
        for (unsigned g = 0; g < 2 && !rc; ++g)
            rc = t < 5 ? check(a, AipaWinReg, AIPA_SRC_RSRC + 0x20 * t + 4 * g, aipa_src_rsrc[t][g])
                       : check(a, AipaWinReg, AIPA_DST_RSRC + 0x20 * (t - 5) + 4 * g, aipa_dst_rsrc[t - 5][g]);
    for (unsigned i = 0; i < sizeof endpoint && !rc; ++i)
        rc = check(a, AipaWinReg, AIPA_ENDP(AIPA_EP_CMD_TX) + endpoint[i], endpoint[i] == 0x20 ? AIPA_CMD_MODE : 0);
    if (rc || (rc = gsi_command(a, 0, AIPA_CH_CMD_TX, 1, 2))) return rc;
    const struct aipa_command nop = { AipaOpRegWrite, { 0, 0, 0 } };
    return command(a, 0, &nop);
}
static int start_tables(struct aipa *a)
{
    struct aipa_command c[AIPA_INIT_COMMANDS];
    int rc = aipa_tables((uint64_t *)(void *)a->arena, AIPA_ARENA, c) ? AipaArgument : 0;
    sync(a, AIPA_AT_ZERO, AIPA_AT_POINTERS - AIPA_AT_ZERO);
    for (unsigned i = 0; i < AIPA_INIT_COMMANDS && !rc; ++i) {
        rc = command(a, 1 + i, &c[i]);
        if (!rc && i == 1) rc = check(a, AipaWinReg, AIPA_PROC_CTX_BASE, AIPA_PROC_CTX);
    }
    for (unsigned i = 3; i < AIPA_INIT_COMMANDS && !rc; ++i) /* both copies of each table */
        for (unsigned shift = 12; shift <= 40 && !rc; shift += 28)
            for (uint32_t j = 0; j < (c[i].data[1] & 4095u) && !rc; j += 4) {
                const uint32_t at = (uint32_t)(c[i].data[1] >> shift & 65535u) + j, want = *words(a, (uint32_t)c[i].data[0] - AIPA_IOVA + j);
                if (sram(a, at) != want) rc = bad(a, at, want, sram(a, at), AipaHardware);
            }
    return rc;
}
int aipa_start(struct aipa *a, int limit)
{
    static int (*const step[])(struct aipa *) = { start_smmu, start_rings, start_command, start_tables };
    if (a->error) return a->error;
    if (!a->arena || !a->smem || a->stage < AipaFirmware || a->stage > AipaTables) return a->error = AipaArgument;
    for (int s = a->stage + 1; s <= AipaTables && s <= limit; ++s) {
        if ((a->error = step[s - AipaSmmu](a))) return a->error;
        a->stage = s;
    }
    ci_setup(&a->shake);
    return 0;
}

/* ---- QMI ---- */
static int say(struct aipa *a, int host, uint32_t port, const uint8_t *body, size_t bytes)
{
    return !bytes || !port ? AipaArgument : a->ops.send(a->ops.context, host, port, body, (uint32_t)bytes);
}
void aipa_modem_port(struct aipa *a, uint32_t port)
{
    if (a->modem_port && port != a->modem_port && !a->error) a->error = AipaNotReady; /* the modem's IPA service went away: no restart */
    else a->modem_port = port;
}
static void handshake(struct aipa *a)
{
    uint8_t out[AIPA_INIT_BYTES];
    const uint32_t now = a->ops.now_ms(a->ops.context);
    if (a->modem_port && !a->shake.modem_ready && (!a->attempts || now - a->sent_ms >= 5000u)) {
        if (a->attempts >= 5) { a->error = AipaTimeout; return; }
        if (!say(a, 0, a->modem_port, out, aipa_init_driver(out, sizeof out, (uint16_t)(a->attempts + 1), a->smem_pa))) a->transaction = (uint16_t)++a->attempts;
        a->sent_ms = now;
    }
    if (ci_ready_step(&a->shake).send_init_complete && !say(a, 1, a->subscriber, out, ci_init_complete_ind(out, sizeof out, 1))) ci_indication_sent(&a->shake);
}
void aipa_from_service(struct aipa *a, uint32_t port, const uint8_t *body, uint32_t bytes)
{
    struct ci_msg m;
    struct ci_init_driver_rsp r = { 0, 0, 0, 0, 0, 0, 0, 0 };
    if (a->error || a->stage < AipaTables || !port || port != a->modem_port) return;
    if (a->notified == 1) {
        const int rc = marble_ipa_notify_reply(body, bytes);
        if (rc != -2) {
            if (rc) { a->error = AipaRefused; a->detail[2] = (uint32_t)rc; }
            else { a->notified = 2; a->stage = AipaQmi; }
            return;
        }
    }
    if (!ci_parse(body, bytes, &m) || !m.txn || m.txn > a->transaction || !ci_init_driver_rsp_parse(&m, &r) || a->shake.modem_ready) { ++a->bad_messages; return; }
    if (r.ok) ci_on_init_driver_success(&a->shake);
    else { a->error = AipaRefused; a->detail[0] = CI_INIT_DRIVER; a->detail[2] = r.error; }
}
void aipa_to_host(struct aipa *a, uint32_t port, const uint8_t *body, uint32_t bytes)
{
    uint8_t out[18 + 4 * MarbleRuleMax];
    struct ci_msg m;
    struct MarbleIpaConfig ignored;
    uint16_t n = 0;
    if (a->error || a->stage < AipaTables || !port) return;
    if (!ci_parse(body, bytes, &m) || m.type != CI_QMI_REQUEST || (a->subscriber && port != a->subscriber)) { ++a->bad_messages; return; }
    if (m.id == 0x23) { /* the filter rules of the uplink; one set, before they are installed */
        if (!a->subscriber || a->published || marble_stage_filters(&a->filters, &m) ||
            marble_ipa_rule_tables(&a->filters, a->arena + AIPA_AT_RULES, 0x4000, a->used)) { ++a->bad_messages; a->filters.count = 0; return; }
        sync(a, AIPA_AT_RULES, 0x4000);
        (void)say(a, 1, port, out, marble_filter_reply(&a->filters, m.txn, out, sizeof out));
        return;
    }
    const uint8_t *status = m.id == CI_DRIVER_INIT_COMPLETE ? ci_find(&m, 1, &n) : 0;
    if ((m.id == CI_DRIVER_INIT_COMPLETE && (!status || n != 1)) || (m.id == 0x27 && marble_ipa_config(&m, &ignored)) ||
        (m.id != CI_INDICATION_REGISTER && m.id != CI_DRIVER_INIT_COMPLETE && m.id != 0x27)) { ++a->bad_messages; return; }
    if (say(a, 1, port, out, ci_success_rsp(out, sizeof out, m.txn, m.id))) return;
    if (m.id == CI_INDICATION_REGISTER) { a->subscriber = port; ci_on_indication_register_answered(&a->shake); }
    else if (m.id == 0x27) a->configured = 1;
    else if (*status == 1) ci_on_driver_init_complete_answered(&a->shake);
}
/* Slots 8..12, once: pipe 2's four empty lists become the modem's rules. The modem stays unaware until it is told (0x24). */
static int publish(struct aipa *a)
{
    struct aipa_command c[AIPA_WAN_COMMANDS];
    uint8_t out[27 + 4 * MarbleRuleMax];
    int rc = 0;
    for (unsigned i = 0; i < 4; ++i) {
        const uint32_t at = aipa_wan_pointer(i), map = at - 8u * (1u + AIPA_WAN_FILTER_INDEX);
        if (sram(a, map) != AIPA_FILTER_PIPES || sram(a, at) != (uint32_t)AIPA_EMPTY_LIST || sram(a, at + 4)) return bad(a, at, (uint32_t)AIPA_EMPTY_LIST, sram(a, at), AipaRefused);
    }
    if (aipa_wan_commands((uint64_t *)(void *)a->arena, AIPA_ARENA, a->used, c)) return AipaArgument;
    sync(a, AIPA_AT_POINTERS, 32);
    for (unsigned i = 0; i < AIPA_WAN_COMMANDS && !rc; ++i) {
        rc = command(a, 1 + AIPA_INIT_COMMANDS + i, &c[i]);
        if (!rc && i && sram(a, aipa_wan_pointer(i - 1)) != *words(a, AIPA_AT_POINTERS + 8 * (i - 1))) rc = bad(a, aipa_wan_pointer(i - 1), i, sram(a, aipa_wan_pointer(i - 1)), AipaHardware);
    }
    if (rc) return rc;
    const volatile int32_t done[12] = { 1, 1, 0, 0, 0, 0, 0, 0, 5, 4, (int32_t)a->filters.generation, 0 };
    if (say(a, 0, a->modem_port, out, marble_ipa_notify(&a->filters, done, out, sizeof out))) return AipaNotReady;
    a->notified = 1;
    return 0;
}

/* ---- data ---- */
static uint32_t ring_at(uint32_t base, uint64_t n) { return base + 16u * (uint32_t)(n % (AIPA_RING_BYTES / 16)); }
static uint32_t slot_at(int tx, uint64_t n) { return tx ? AIPA_AT_TX + AIPA_TX_STRIDE * (uint32_t)(n % AIPA_TX_SLOTS) : AIPA_AT_RX + AIPA_RX_STRIDE * (uint32_t)(n % AIPA_RX_SLOTS); }
static void post(struct aipa *a, const struct aipa_ring *r, uint64_t n, uint32_t slot, uint32_t bytes, uint32_t flags)
{
    const uint32_t at = ring_at(r->transfer_base - AIPA_IOVA, n);
    uint32_t *tre = words(a, at);
    tre[0] = AIPA_IOVA + slot; tre[1] = 0; tre[2] = bytes; tre[3] = flags;
    sync(a, at, 16);
}
static void refill(struct aipa *a)
{
    const struct aipa_ring *r = &a->ring[AipaWanRx];
    const uint64_t before = a->rx_head;
    for (; a->rx_head - a->rx_tail < AIPA_RX_SLOTS; ++a->rx_head) {
        const uint32_t slot = slot_at(0, a->rx_head);
        a->arena[slot + AIPA_RX_BYTES] = 0xa5;
        sync(a, slot, AIPA_RX_STRIDE);
        post(a, r, a->rx_head, slot, AIPA_RX_BYTES, 0x20700);
    }
    if (before != a->rx_head) wr(a, AipaWinGsi, AIPA_CH_DB(r->channel), ring_at(r->transfer_base, a->rx_head));
}
static int open_data(struct aipa *a)
{
    /* Framing: a 4-byte QMAP header, no checksum offload, no aggregation (marble's set). RSRC_GRP 0x38 is group DL = 1 for the
     * consumer on v5.2 (both sources). Head-of-line timer 31 ms. */
    static const struct { uint8_t rx, at; uint32_t value; } set[] = {
        { 0, 0x08, 0 }, { 0, 0x0c, 0 }, { 0, 0x10, 0x44 }, { 0, 0x14, 1 }, { 0, 0x20, 0 }, { 0, 0x24, 0 }, { 0, 0x34, 0 }, { 0, 0x38, 0 }, { 0, 0x3c, 4 },
        { 0, 0x40, 0 }, { 1, 0x08, 0 }, { 1, 0x10, 0x2800c4 }, { 1, 0x14, 0xb }, { 1, 0x18, 0xff000000 }, { 1, 0x24, 0 }, { 1, 0x2c, 0 }, { 1, 0x38, 1 },
        { 1, 0x40, 0 }, { 1, 0x30, 1u << 8 | 31 }, { 1, 0x2c, 1 }, { 1, 0x2c, 1 },
    };
    int rc = 0;
    for (unsigned i = 0; i < sizeof set / sizeof set[0] && !rc; ++i) rc = check(a, AipaWinReg, AIPA_ENDP(set[i].rx ? AIPA_EP_WAN_RX : AIPA_EP_WAN_TX) + set[i].at, set[i].value);
    if (rc || (rc = gsi_command(a, 0, AIPA_CH_WAN_RX, 1, 2)) || (rc = gsi_command(a, 0, AIPA_CH_WAN_TX, 1, 2)) || (rc = healthy(a))) return rc;
    wr(a, AipaWinGsi, AIPA_CH_DB(AIPA_CH_WAN_RX) + 4, 0);
    wr(a, AipaWinGsi, AIPA_CH_DB(AIPA_CH_WAN_TX) + 4, 0);
    refill(a);
    a->open = 1;
    a->stage = AipaWan;
    return 0;
}
static unsigned family(const uint8_t *ip, uint32_t n)
{
    if (n >= 20 && n <= AIPA_MTU && ip[0] >> 4 == 4 && (ip[0] & 15) >= 5 && (ip[0] & 15u) * 4 <= n && (uint32_t)(ip[2] << 8 | ip[3]) == n) return 4;
    if (n >= 40 && n <= AIPA_MTU && ip[0] >> 4 == 6 && (uint32_t)(ip[4] << 8 | ip[5]) + 40 == n) return 6;
    return 0;
}
static void discard(struct aipa *a, const uint8_t *p, uint32_t n, uint32_t why)
{
    if (a->rx_bad < AipaBadFrames) {
        uint8_t b[14] = {0};
        for (uint32_t i = 0; i < sizeof b && i < n; ++i) b[i] = p[i];
        uint32_t *f = a->bad_frame[a->rx_bad];
        f[0] = (uint32_t)b[0] << 24 | (uint32_t)b[1] << 16 | (uint32_t)b[2] << 8 | b[3];
        f[1] = n << 16 | (uint32_t)b[4] << 8 | b[5];
        f[2] = (uint32_t)b[6] << 24 | (uint32_t)b[7] << 16 | (b[4] >> 4 == 4 ? (uint32_t)b[13] << 8 : 0) | why;
    }
    ++a->rx_bad;
}
static void deliver(struct aipa *a, const uint8_t *p, uint32_t n)
{
    /* The phone sends a buffer of four zero bytes now and then (one per ping in the 2026-12-31 test): an empty frame, not a damaged one. */
    if (n == 4 && !(p[0] | p[1] | p[2] | p[3])) { ++a->rx_empty; return; }
    while (n >= 4) {
        const uint32_t length = (uint32_t)(p[2] << 8 | p[3]), pad = p[0] & 63u, mux = p[1];
        if (!length || length > n - 4 || pad >= length || (p[0] & 0xc0)) break; /* commands and the v5 header were not asked for */
        const unsigned f = family(p + 4, length - pad);
        if (f && mux >= 1 && mux <= 4) {
            ++a->rx_packets;
            if (a->receive) a->receive(a->receive_context, mux, p + 4, length - pad, f);
        } else discard(a, p, n, AipaBadPacket);
        p += 4 + length;
        n -= 4 + length;
    }
    if (n) discard(a, p, n, n < 4 ? AipaBadTail : AipaBadHeader);
}
static int drain(struct aipa *a, int tx)
{
    const struct aipa_ring *r = &a->ring[tx ? AipaWanTx : AipaWanRx];
    uint64_t *tail = tx ? &a->tx_tail : &a->rx_tail;
    const uint64_t head = tx ? a->tx_head : a->rx_head, start = *tail;
    const uint32_t rp = gsi(a, AIPA_EV_CTX(r->event) + 0x10);
    if (rp - r->event_base >= AIPA_RING_BYTES || (rp & 15u)) return bad(a, AIPA_EV_CTX(r->event) + 0x10, r->event_base, rp, AipaHardware);
    while (rp != ring_at(r->event_base, *tail)) {
        const uint32_t at = ring_at(r->event_base - AIPA_IOVA, *tail), *ev = words(a, at), bytes = (sync(a, at, 16), ev[2] & 65535u);
        if (*tail == head || ev[0] != ring_at(r->transfer_base, *tail) || ev[1] || ev[2] >> 24 != 2 || ev[3] >> 24 != r->channel) return bad(a, at, ev[2], ev[0], AipaHardware);
        if (!tx) {
            const uint32_t slot = slot_at(0, *tail);
            sync(a, slot, AIPA_RX_STRIDE);
            if (a->arena[slot + AIPA_RX_BYTES] != 0xa5) return bad(a, slot, 0xa5, a->arena[slot + AIPA_RX_BYTES], AipaHardware);
            deliver(a, a->arena + slot, bytes);
        }
        ++*tail;
    }
    if (start != *tail) {
        wr(a, AipaWinGsi, AIPA_EV_DB(r->event), ring_at(r->event_base, *tail - 1));
        if (tx) a->tx_since = a->ops.now_ms(a->ops.context);
    }
    return 0;
}
int aipa_send(struct aipa *a, uint32_t mux, const uint8_t *ip, uint32_t bytes)
{
    if (!a->open || a->error) return AipaNotReady;
    if (!ip || mux < 1 || mux > 4 || bytes < 20 || bytes > AIPA_MTU || !family(ip, bytes)) return AipaArgument;
    if (a->tx_head - a->tx_tail >= AIPA_TX_SLOTS) return AipaRefused;
    const struct aipa_ring *r = &a->ring[AipaWanTx];
    const uint32_t slot = slot_at(1, a->tx_head);
    uint8_t *frame = a->arena + slot;
    frame[0] = 0; frame[1] = (uint8_t)mux; frame[2] = (uint8_t)(bytes >> 8); frame[3] = (uint8_t)bytes;
    for (uint32_t i = 0; i < bytes; ++i) frame[4 + i] = ip[i];
    sync(a, slot, bytes + 4);
    post(a, r, a->tx_head, slot, bytes + 4, 0x20600);
    if (a->tx_head == a->tx_tail) a->tx_since = a->ops.now_ms(a->ops.context);
    ++a->tx_head;
    wr(a, AipaWinGsi, AIPA_CH_DB(r->channel), ring_at(r->transfer_base, a->tx_head));
    return 0;
}
int aipa_poll(struct aipa *a, int limit)
{
    if (a->error || a->stage < AipaTables || limit < AipaQmi) return a->error;
    handshake(a);
    if (!a->error && !a->published && a->shake.indication_sent && a->configured && a->filters.count) {
        a->published = 1;
        a->error = publish(a);
    }
    if (!a->error && a->stage == AipaQmi && limit >= AipaWan) a->error = open_data(a);
    if (!a->error && a->open && !(a->error = drain(a, 1)) && !(a->error = drain(a, 0))) {
        const uint32_t now = a->ops.now_ms(a->ops.context);
        if (a->tx_head != a->tx_tail && now - a->tx_since >= 3000u) a->error = bad(a, AIPA_CH_WAN_TX, (uint32_t)a->tx_head, (uint32_t)a->tx_tail, AipaTimeout);
        else refill(a);
        if (!a->error && now - a->checked_ms >= 1000u) {
            a->checked_ms = now;
            if (!(a->error = healthy(a)) && gsi(a, AgGlobIrq) & 1u) a->error = bad(a, AgErrorLog, 0, gsi(a, AgErrorLog), AipaHardware);
        }
    }
    if (a->error) a->open = 0;
    return a->error;
}
