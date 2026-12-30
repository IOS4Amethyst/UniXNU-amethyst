/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host test of the IPA v5.2 driver core. The fake SMMU, GSI, IPA and modem below use their own literal numbers (from the sources named in
 * AmethystIpaV52.h, checked by scripts/check-amethyst-ipa-host.py), so a wrong constant in the driver shows up here. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "AmethystIpaFirmware.h"
#include "IpaCore.h"

#define CHECK(x) do { if (!(x)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #x); exit(1); } } while (0)
#define PA 0x8c0004000ull
#define SMEM_PA 0x81d10008u

static uint32_t smmu[0x100000 / 4], gsi[0xfc000 / 4], ipa[0x15000 / 4], smem[0xb000 / 4];
static uint8_t *arena;
static uint32_t now, done[32], faults, stuck_channel, corrupt_guard, tx_frames, deaf;
static uint8_t last_tx[2048];
static uint32_t last_tx_bytes, bad_region_write;
static struct aipa core;

/* The device's view: a walk of the tables in the context bank stream 0x4a0 is routed to. */
static uint8_t imem_seen[1];
static uint8_t *reach(uint64_t iova, uint32_t bytes)
{
    unsigned bank = 0, hits = 0;
    for (unsigned i = 0; i < 128; ++i)
        if (smmu[(0x800 + 4 * i) / 4] >> 31 && (smmu[(0x800 + 4 * i) / 4] & 0x7fff) == 0x4a0) { bank = smmu[(0xc00 + 4 * i) / 4] & 255; ++hits; }
    if (hits != 1) { ++faults; return NULL; }
    const uint32_t cb = (128 + bank) * 4096;
    if (!(smmu[cb / 4] & 1)) { ++faults; return NULL; }
    uint64_t table;
    memcpy(&table, &smmu[(cb + 0x20) / 4], 8);
    table &= 0xfffffffff000ull;
    for (int shift = 30; shift >= 12; shift -= 9) {
        if (table < PA || table >= PA + AIPA_DMA_BYTES) { ++faults; return NULL; }
        uint64_t e;
        memcpy(&e, arena + (table - PA) + 8 * (iova >> shift & 511), 8);
        if ((e & 3) != 3) { ++faults; return NULL; }
        table = e & 0xfffffffff000ull;
    }
    const uint64_t pa = table | (iova & 4095);
    if (pa >= 0x81d00000 && pa < 0x81f00000) return pa >= SMEM_PA && pa + bytes <= SMEM_PA + 0xb000 ? (uint8_t *)smem + (pa - SMEM_PA) : NULL;
    if (pa >= 0x14683000 && pa < 0x14685000 && pa == iova) return imem_seen;
    if (pa < PA || pa + bytes > PA + AIPA_DMA_BYTES) { ++faults; return NULL; }
    return arena + (pa - PA);
}
static void sram_copy(uint32_t to, uint64_t from, uint32_t bytes)
{
    CHECK(to + bytes <= 0x5000 && to >= 0x280 && bytes);
    const uint8_t *p = reach(from, bytes);
    if (p) memcpy((uint8_t *)ipa + 0x10000 + to, p, bytes);
}
static void complete(unsigned ch, unsigned ev, uint32_t tre, uint32_t bytes)
{
    const uint32_t n = done[ch]++ % 256, base = gsi[(0x1c008 + 0x80 * ev) / 4];
    uint32_t *e = (uint32_t *)(void *)reach(base + 16 * n, 16);
    if (!e) return;
    e[0] = tre; e[1] = 0; e[2] = 2u << 24 | bytes; e[3] = ch << 24;
    gsi[(0x1c010 + 0x80 * ev) / 4] = base + 16 * ((n + 1) % 256);
}
static void execute(uint32_t opcode, const uint64_t d[3])
{
    switch (opcode) {
    case 12: CHECK((d[0] >> 16 & 0xffff) == (d[1] ? 0x404 : 0) && (!d[1] || d[0] >> 32 == 16)); break;
    case 9: CHECK((d[1] & 0xfff) == 0x420 && (d[1] >> 12) == 0x708); sram_copy(0x708, d[0], 0x420); break;
    case 19: CHECK(!(d[0] & 0xffff)); sram_copy(d[0] >> 32 & 0xffff, d[1], d[0] >> 16 & 0xffff); break;
    case 3: case 4: case 7: case 8:
        CHECK((d[1] & 0xfff) == (opcode < 5 ? 48u : 152u) && (d[1] >> 28 & 0xfff) == (d[1] & 0xfff));
        sram_copy(d[1] >> 12 & 0xffff, d[2], d[1] & 0xfff);
        sram_copy(d[1] >> 40 & 0xffff, d[0], d[1] & 0xfff);
        break;
    default: CHECK(!"opcode");
    }
}
static void doorbell(unsigned ch, uint32_t wp)
{
    const uint32_t ctx = (0x14000 + 0x80 * ch) / 4, base = gsi[ctx + 2], ev = gsi[ctx + 1] >> 24;
    CHECK((gsi[ctx] >> 20 & 15) == 2 && wp >= base && wp < base + 4096);
    if (ch == stuck_channel) return;
    while (base + 16 * (done[ch] % 256) != wp && ch != 9) {
        const uint32_t at = base + 16 * (done[ch] % 256);
        const uint32_t *tre = (const uint32_t *)(const void *)reach(at, 16);
        if (!tre) return;
        if (ch == 6) {
            uint64_t d[3];
            const uint8_t *p = reach(tre[0], 24);
            CHECK(tre[3] == 0x30600 && !tre[1] && p);
            memcpy(d, p, 24);
            execute(tre[2], d);
            if (corrupt_guard) ipa[(0x10000 + corrupt_guard) / 4] = 0;
        } else {
            CHECK(ch == 5 && tre[3] == 0x20600 && tre[2] <= 2048);
            const uint8_t *p = reach(tre[0], tre[2]);
            CHECK(p);
            memcpy(last_tx, p, last_tx_bytes = tre[2]);
            ++tx_frames;
        }
        complete(ch, ev, at, 0);
    }
}
static uint32_t *window(unsigned w, uint32_t at)
{
    CHECK(!(at & 3) && at < (w == AipaWinSmmu ? sizeof smmu : w == AipaWinGsi ? sizeof gsi : sizeof ipa));
    return (w == AipaWinSmmu ? smmu : w == AipaWinGsi ? gsi : ipa) + at / 4;
}
static uint32_t op_read(void *c, unsigned w, uint32_t at) { (void)c; return *window(w, at); }
static void op_write(void *c, unsigned w, uint32_t at, uint32_t v)
{
    (void)c;
    if (w == AipaWinSmmu && at >= 128 * 4096 && (at & 4095) == 0x58) { *window(w, at) &= ~v; return; }
    if (w == AipaWinSmmu && at >= (128 + 64) * 4096u) ++bad_region_write;
    if (w == AipaWinReg && (at == 0x404 || at == 0x48 || at == 0x5c || at == 0x70 || at == 0x74)) ++bad_region_write; /* v5.5 places */
    if (w != AipaWinGsi) { *window(w, at) = v; return; }
    if (at == 0x25098) { gsi[0x25090 / 4] &= ~v; return; }
    if (at == 0x250a4) { gsi[0x2509c / 4] &= ~v; return; }
    if (at == 0x25008 || at == 0x25010) {
        const unsigned id = v & 255, op = v >> 24, ev = at == 0x25010;
        uint32_t *ctx = &gsi[((ev ? 0x1c000 : 0x14000) + 0x80 * id) / 4];
        CHECK(id < (ev ? 4u : 10u));
        if (!ev && id == stuck_channel) return;
        if (op == 0) CHECK(!(*ctx >> 20 & 15)); else CHECK(op == 1 && !ev && (*ctx >> 20 & 15) == 1);
        if (op == 1) {
            const uint32_t e = ctx[1] >> 24;
            const uint32_t *r = &ipa[(0x1000 + 0x80 * (id == 6 ? 9 : id == 5 ? 2 : 18)) / 4];
            CHECK(ctx[2] == 0x20000000 + 0x2000 * e && ctx[1] % 0x10000 == 4096);
            if (id == 6) CHECK(r[8] == 0xb3 && gsi[0x14348 / 4] == (1u << 24 | 1u << 10 | 15));
            else CHECK((id == 5 && r[4] == 0x44 && r[15] == 4 && r[14] == 0) || (id == 9 && r[14] == 1 && r[11] == 1 && r[5] == 0xb));
        }
        *ctx = (*ctx & ~(15u << 20)) | (op + 1) << 20;
        gsi[(ev ? 0x2509c : 0x25090) / 4] |= 1u << id;
        return;
    }
    if (at >= 0x24000 && at < 0x24100 && !(at & 4)) { *window(w, at) = v; doorbell((at - 0x24000) / 8, v); return; }
    if (((at >= 0x14000 && at < 0x15000) || (at >= 0x1c000 && at < 0x1d000)) && !(at & 127)) { *window(w, at) = (v & ~(15u << 20)) | (*window(w, at) & 15u << 20); return; }
    if (at >= 0x1c000 && at < 0x1d000 && (at & 127) == 8) gsi[at / 4 + 2] = v; /* the read pointer starts at the base */
    *window(w, at) = v;
}
static uint64_t op_read64(void *c, unsigned w, uint32_t at) { uint64_t v; (void)c; CHECK(!(at & 7)); memcpy(&v, window(w, at), 8); return v; }
static void op_write64(void *c, unsigned w, uint32_t at, uint64_t v) { (void)c; CHECK(!(at & 7)); memcpy(window(w, at), &v, 8); }
static void op_sync(void *c, void *p, size_t n) { (void)c; CHECK((uint8_t *)p >= arena && (uint8_t *)p + n <= arena + AIPA_DMA_BYTES); }
static void op_sleep(void *c, unsigned ms) { (void)c; now += ms; }
static uint32_t op_now(void *c) { (void)c; return now; }

static struct { int host; uint32_t port, bytes; uint8_t body[512]; } sent[16];
static unsigned sent_count;
static int op_send(void *c, int host, uint32_t port, const uint8_t *body, uint32_t bytes)
{
    (void)c;
    if (deaf) return -12;
    CHECK(sent_count < 16 && bytes <= 512);
    sent[sent_count].host = host; sent[sent_count].port = port; sent[sent_count].bytes = bytes;
    memcpy(sent[sent_count++].body, body, bytes);
    return 0;
}

static void reset(void)
{
    memset(smmu, 0, sizeof smmu); memset(gsi, 0, sizeof gsi); memset(ipa, 0x77, sizeof ipa); memset(smem, 0, sizeof smem);
    memset(done, 0, sizeof done); memset(arena, 0x5a, AIPA_DMA_BYTES); memset(ipa, 0, 0x10000);
    sent_count = faults = corrupt_guard = tx_frames = deaf = bad_region_write = 0; stuck_channel = 99; now = 1000;
    smmu[0] = 1u << 10;
    smmu[0x20 / 4] = 1u << 30 | 1u << 27 | 1u << 14 | 128; /* id registers: 128 groups, 72 banks as the phone's logs show (last bank 71) */
    smmu[0x24 / 4] = 6u << 28 | 72;
    smmu[0x28 / 4] = 1u << 12 | 2u << 8 | 2u << 4 | 2;
    const uint32_t others[][2] = { { 0x1400, 71 }, { 0x1401, 71 }, { 0x60, 71 }, { 0x1c00, 1 }, { 0x4a2, 2 } };
    for (unsigned i = 0; i < 5; ++i) { smmu[(0x800 + 4 * i) / 4] = 1u << 31 | others[i][0]; smmu[(0xc00 + 4 * i) / 4] = others[i][1]; }
    smmu[(0x1000 + 4 * 71) / 4] = 0x10000; smmu[(0x1800 + 4 * 71) / 4] = 1;
    smmu[(0x1000 + 4 * 1) / 4] = 0x10000; smmu[(128 + 1) * 1024] = 1; smmu[(128 + 1) * 1024 + 9] = 1u << 16; /* bank 1: live, ASID 1 */
    gsi[0x25000 / 4] = 1; gsi[0x25040 / 4] = 10; gsi[0x25050 / 4] = 10; /* channel 9 is the highest one used */
    ipa[0] = 0x0b0e0b13; ipa[0x40 / 4] = 0x3fe8 / 8; ipa[0x2c / 4] = 1;
    memset(&core, 0, sizeof core);
    const struct aipa_ops ops = { NULL, op_read, op_write, op_read64, op_write64, op_sync, op_sleep, op_now, op_send };
    core.ops = ops; core.arena = arena; core.arena_pa = PA; core.smem = smem; core.smem_pa = SMEM_PA; core.stage = AipaFirmware;
}
static uint64_t sram64(uint32_t at) { uint64_t v; memcpy(&v, (uint8_t *)ipa + 0x10000 + at, 8); return v; }

static size_t request(uint8_t *out, uint16_t id, const uint8_t *tlv, size_t n)
{
    struct ci_buf b = { out, 512, 0, 0 };
    ci_header(&b, 0, 7, id); ci_put(&b, tlv, n);
    return ci_finish(&b);
}
static unsigned packets; static uint32_t packet_mux;
static void on_packet(void *c, uint32_t mux, const uint8_t *ip, uint32_t n, uint32_t f) { (void)c; CHECK(n == 28 && f == 4 && ip[0] == 0x45); packet_mux = mux; ++packets; }
static void packet(uint8_t ip[28]) { memset(ip, 0, 28); ip[0] = 0x45; ip[3] = 28; }

static void rx(uint32_t bytes) /* the fake IPA fills the next posted buffer */
{
    const uint32_t at = 0x20006000 + 16 * (done[9] % 256);
    CHECK(gsi[0x24048 / 4] != at);
    complete(9, 3, at, bytes);
}

static void good_path(void)
{
    uint8_t m[512], out[512];
    reset();
    CHECK(aipa_start(&core, AipaSmmu) == 0 && core.stage == AipaSmmu);   /* as the kernel does: this step under the table's lock */
    CHECK(aipa_start(&core, AipaWan) == 0 && core.stage == AipaTables && !faults && !bad_region_write);
    CHECK(core.domain.bank == 3 && core.domain.slot == 5 && core.domain.asid == 2);
    CHECK((smmu[(0x1000 + 12) / 4] >> 16 & 3) == 1);
    CHECK(smem[0] == 12);
    /* registers at their v5.2 places */
    CHECK(ipa[0x2c / 4] == 0x181 && ipa[0x38 / 4] == 0x0b0b && ipa[0x54 / 4] == 13 && ipa[0x58 / 4] == 13 && ipa[0x478 / 4] == 0xb40);
    CHECK(ipa[0x4ac / 4] == 0x00180e8e && ipa[0x4b0 / 4] == 0x800000bf && ipa[0x4b4 / 4] == 0xb63 && ipa[0x4a8 / 4] == 256);
    static const uint32_t src[5][2] = { { 0x07010701, 0x500 }, { 0x08080808, 0x808 }, { 0x0c0c0a0a, 0xc0c }, { 0x3f003f00, 0x3f00 }, { 0x0f0f0f0f, 0xc0c } };
    static const uint32_t dst[3][2] = { { 0x03030303, 0x17170000 }, { 0x02010201, 0 }, { 0x3f013f01, 0 } };
    for (unsigned t = 0; t < 5; ++t) CHECK(!memcmp(&ipa[(0x500 + 32 * t) / 4], src[t], 8) && !ipa[(0x508 + 32 * t) / 4]);
    for (unsigned t = 0; t < 3; ++t) CHECK(!memcmp(&ipa[(0x600 + 32 * t) / 4], dst[t], 8) && !ipa[(0x608 + 32 * t) / 4]);
    /* SRAM: tables, cleared regions, guards, and nothing else */
    static const uint16_t route[] = { 0x488, 0x528, 0x5c8, 0x668 }, filter[] = { 0x288, 0x308, 0x388, 0x408 };
    for (unsigned i = 0; i < 4; ++i) {
        for (unsigned j = 0; j < 19; ++j) CHECK(sram64(route[i] + 8 * j) == 0x20009000);
        CHECK(sram64(filter[i]) == 0x4a5);
        for (unsigned j = 1; j <= 5; ++j) CHECK(sram64(filter[i] + 8 * j) == 0x20009000);
        CHECK(sram64(route[i] - 8) == 0xdeadbeefdeadbeef && sram64(filter[i] - 8) == 0xdeadbeefdeadbeef);
    }
    for (uint32_t at = 0x708; at < 0xb28; at += 8) CHECK(!sram64(at));
    for (uint32_t at = 0xb40; at < 0x1860; at += 8) CHECK(!sram64(at));
    for (uint32_t at = 0x2898; at < 0x35e0; at += 8) CHECK(!sram64(at));
    static const uint16_t guard[] = { 0x700, 0xb38, 0x1860, 0x2890, 0x3ee0 };
    for (unsigned i = 0; i < 5; ++i) CHECK(sram64(guard[i]) == 0xdeadbeefdeadbeef);
    static const uint16_t foreign[][2] = { { 0, 0x280 }, { 0x1868, 0x2890 }, { 0x35e0, 0x3ee0 }, { 0x3ee8, 0x5000 } };
    for (unsigned i = 0; i < 4; ++i) for (uint32_t at = foreign[i][0]; at < foreign[i][1]; ++at) CHECK(((uint8_t *)ipa)[0x10000 + at] == 0x77);

    /* only the arena, the IMEM window and item 497 are mapped */
    unsigned pages = 0;
    for (uint64_t at = 0; at < 1ull << 32; at += 4096) {
        const uint32_t before = faults;
        uint8_t *p = reach(at, 1);
        if (faults == before) { ++pages; CHECK(p || (at >= 0x81d10000 && at < 0x81d1c000)); }
        CHECK((p == imem_seen) == (at >= 0x14683000 && at < 0x14685000));
        faults = before;
    }
    CHECK(pages == AIPA_ARENA / 4096 + 12 + 2 && core.table_result.leaf_pages == pages);

    /* QMI */
    CHECK(aipa_poll(&core, AipaWan) == 0 && !sent_count);
    aipa_modem_port(&core, 40);
    CHECK(aipa_poll(&core, AipaWan) == 0 && sent_count == 1 && !sent[0].host && sent[0].port == 40 && sent[0].bytes == 189);
    static const uint8_t want[] = { 0,1,0,0x21,0,182,0, 0x10,4,0,3,0,0,0, 0x11,8,0,8,7,0,0,0x47,9,0,0, 0x12,8,0,0x28,5,0,0,10,0,0,0, 0x13,8,0,0x68,6,0,0,10,0,0,0,
        0x14,4,0,8,3,0,0, 0x15,4,0,8,4,0,0, 0x16,8,0,0x98,0x28,0,0,0x48,13,0,0, 0x17,4,0,18,0,0,0, 0x19,8,0,0x40,11,0,0,0x5f,0x16,0,0,
        0x1b,8,0,0x88,4,0,0,10,0,0,0, 0x1c,8,0,0xc8,5,0,0,10,0,0,0, 0x1d,4,0,0x88,2,0,0, 0x1e,4,0,0x88,3,0,0, 0x1f,4,0,0x68,0x18,0,0, 0x20,4,0,0x60,0,0,0,
        0x21,4,0,0x70,0x28,0,0, 0x22,4,0,0x20,0,0,0, 0x23,10,0,0xd0,0x1c,0,0,0x40,3,0,0,128,179, 0x24,8,0,0,0,0,0,0,0xb0,0,0, 0x25,8,0,8,0,0xd1,0x81,0,8,0,0 };
    CHECK(sizeof want == 189 && !memcmp(sent[0].body, want, 189));
    now += 5001;
    CHECK(aipa_poll(&core, AipaWan) == 0 && sent_count == 2 && sent[1].body[1] == 2);
    sent_count = 0;
    static const uint8_t ok[] = { 2, 1, 0, 0x21, 0, 7, 0, 2, 4, 0, 0, 0, 0, 0 };
    aipa_from_service(&core, 41, ok, sizeof ok); CHECK(!core.shake.modem_ready);
    aipa_from_service(&core, 40, ok, sizeof ok); CHECK(core.shake.modem_ready);
    size_t n = request(m, 0x20, NULL, 0);
    aipa_to_host(&core, 50, m, n);
    n = request(m, 0x35, (const uint8_t[]){ 1, 1, 0, 1 }, 4);
    aipa_to_host(&core, 50, m, n);
    CHECK(sent_count == 2 && sent[0].host && sent[1].port == 50 && sent[1].body[3] == 0x35);
    CHECK(aipa_poll(&core, AipaWan) == 0 && sent_count == 3 && sent[2].body[0] == 4 && sent[2].body[3] == 0x22 && core.stage == AipaTables);
    n = request(m, 0x27, (const uint8_t[]){ 0x10, 4, 0, 1, 0, 0, 0 }, 7);
    aipa_to_host(&core, 50, m, n);
    CHECK(core.configured && sent_count == 4);
    /* one rule: IPv4, protocol equation, route 3, hashable, id 9 */
    uint8_t tlv[4 + 173] = { 0x15, 174, 0, 1 }, *r = tlv + 4;
    r[4] = 2; r[8] = 1; r[9] = 6; r[158] = 1; r[159] = 3; r[168] = 9; r[172] = 1;
    n = request(m, 0x23, tlv, sizeof tlv);
    aipa_to_host(&core, 51, m, n); CHECK(!core.filters.count); /* not the subscriber */
    aipa_to_host(&core, 50, m, n);
    CHECK(core.filters.count == 1 && sent_count == 5 && core.used[1] == 16 && !core.used[0]);
    CHECK(aipa_poll(&core, AipaWan) == 0 && core.notified == 1 && !core.open && sent_count == 6 && sent[5].body[3] == 0x24);
    CHECK(sram64(0x298) == 0x2000d000 && sram64(0x318) == 0x20009000 && sram64(0x398) == 0x20009000 && sram64(0x418) == 0x20009000);
    CHECK(sram64(0x290) == 0x20009000 && sram64(0x2a0) == 0x20009000 && core.stage == AipaTables);
    static const uint8_t noted[] = { 2, 2, 0, 0x24, 0, 7, 0, 2, 4, 0, 0, 0, 0, 0 };
    aipa_from_service(&core, 40, noted, sizeof noted);
    CHECK(core.stage == AipaQmi && aipa_send(&core, 1, m, 28) == AipaNotReady);
    CHECK(aipa_poll(&core, AipaWan) == 0 && core.open && core.stage == AipaWan && ipa[(0x1000 + 0x80 * 18 + 0x30) / 4] == 0x11f);

    /* data, long enough to wrap every ring */
    uint8_t ip[28];
    packet(ip);
    core.receive = on_packet;
    CHECK(aipa_send(&core, 5, ip, 28) == AipaArgument && aipa_send(&core, 1, ip, 27) == AipaArgument && aipa_send(&core, 0, ip, 28) == AipaArgument);
    for (unsigned i = 0; i < 700; ++i) {
        CHECK(aipa_send(&core, 1 + i % 4, ip, 28) == 0 && last_tx_bytes == 32 && last_tx[1] == 1 + i % 4 && last_tx[3] == 28 && !memcmp(last_tx + 4, ip, 28));
        uint8_t *slot = arena + 0x20000 + 65536 * (done[9] % 16);
        const uint8_t head[4] = { 0, (uint8_t)(1 + i % 4), 0, 28 };
        for (unsigned k = 0; k < 2; ++k) { memcpy(slot + 32 * k, head, 4); memcpy(slot + 32 * k + 4, ip, 28); }
        rx(64);
        CHECK(aipa_poll(&core, AipaWan) == 0 && packets == 2 * (i + 1) && packet_mux == 1 + i % 4);
    }
    CHECK(tx_frames == 700 && !core.rx_bad && !faults && !bad_region_write);
    const uint8_t cut[4] = { 0, 1, 0, 28 }; /* 28 bytes announced, 20 received */
    uint8_t *next = arena + 0x20000 + 65536 * (done[9] % 16);
    memcpy(next, cut, 4); memcpy(next + 4, ip, 28);
    rx(24);
    CHECK(aipa_poll(&core, AipaWan) == 0 && packets == 1400 && core.rx_bad == 1);
    next = arena + 0x20000 + 65536 * (done[9] % 16);
    memset(next, 0, 8);
    rx(4);
    CHECK(aipa_poll(&core, AipaWan) == 0 && packets == 1400 && core.rx_bad == 1 && core.rx_empty == 1);
    next = arena + 0x20000 + 65536 * (done[9] % 16); /* the next packet still arrives */
    memcpy(next, (const uint8_t[]){ 0, 1, 0, 28 }, 4); memcpy(next + 4, ip, 28);
    rx(32);
    CHECK(aipa_poll(&core, AipaWan) == 0 && packets == 1401 && core.rx_empty == 1);
    packets = 1400;
    CHECK(core.bad_frame[0][0] == 0x0001001c && core.bad_frame[0][1] == (24u << 16 | (uint32_t)ip[0] << 8 | ip[1]));
    CHECK(core.bad_frame[0][2] == (28u << 16 | (uint32_t)ip[9] << 8 | AipaBadHeader) && !core.bad_frame[1][0]);
    static const uint8_t command[12] = { 0x80, 1, 0, 8, 0x0b, 0x01, 0, 0, 1, 2, 3, 4 }; /* a QMAP command: noted, not delivered; its body is not kept */
    next = arena + 0x20000 + 65536 * (done[9] % 16);
    memcpy(next, command, sizeof command);
    rx(sizeof command);
    CHECK(aipa_poll(&core, AipaWan) == 0 && packets == 1400 && core.rx_bad == 2);
    CHECK(core.bad_frame[1][0] == 0x80010008 && core.bad_frame[1][1] == (12u << 16 | 0x0b01) && core.bad_frame[1][2] == AipaBadHeader);
    next = arena + 0x20000 + 65536 * (done[9] % 16);
    memcpy(next, (const uint8_t[]){ 0, 9, 0, 28 }, 4); memcpy(next + 4, ip, 28); next[32] = 7; /* an unknown mux, then a stray byte */
    rx(33);
    CHECK(aipa_poll(&core, AipaWan) == 0 && packets == 1400 && core.rx_bad == 4);
    CHECK((core.bad_frame[2][2] & 255) == AipaBadPacket && core.bad_frame[3][0] == 0x07000000 && core.bad_frame[3][1] == 1u << 16 && core.bad_frame[3][2] == AipaBadTail);
    /* damaged receive data never reads past its length and never reaches the receiver as a packet with a wrong size */
    srand(1);
    core.receive = NULL;
    for (unsigned i = 0; i < 3000; ++i) {
        uint8_t *slot = arena + 0x20000 + 65536 * (done[9] % 16);
        for (unsigned k = 0; k < 64; ++k) slot[k] = (uint8_t)rand();
        rx((uint32_t)rand() % 65);
        CHECK(aipa_poll(&core, AipaWan) == 0);
    }
    CHECK(core.rx_bad);
    /* a full queue, a stuck channel, a buffer overrun */
    stuck_channel = 5;
    for (unsigned i = 0; i < 8; ++i) CHECK(aipa_send(&core, 1, ip, 28) == 0);
    CHECK(aipa_send(&core, 1, ip, 28) == AipaRefused && aipa_poll(&core, AipaWan) == 0);
    now += 3001;
    CHECK(aipa_poll(&core, AipaWan) == AipaTimeout && !core.open && aipa_send(&core, 1, ip, 28) == AipaNotReady);
    (void)out;
}
static int fails(int limit) { const int rc = aipa_start(&core, limit); CHECK(rc < 0 && core.error == rc && core.stage < limit); return rc; }
static void failures(void)
{
    reset(); CHECK(aipa_start(&core, AipaSmmu) == 0 && core.stage == AipaSmmu && !gsi[0x14300 / 4] && !ipa[0x38 / 4]); /* the limit holds */
    reset(); smmu[0x810 / 4] = 1u << 31 | 0x4a0; CHECK(fails(4) == AipaSmmuMapped);
    reset(); smmu[0x810 / 4] = 1u << 31 | 1u << 16 | 0x4a1; CHECK(fails(4) == AipaSmmuMapped); /* a mask that covers it */
    reset(); smmu[0] = 0; CHECK(fails(4) == AipaSmmuUnsupported);
    reset(); for (unsigned i = 0; i < 128; ++i) smmu[(0x800 + 4 * i) / 4] = 1u << 31 | (0x2000 + i); CHECK(fails(4) == AipaSmmuNoSlot);
    reset(); for (unsigned i = 1; i < 64; ++i) smmu[(0x1000 + 4 * i) / 4] = 0x10000; CHECK(fails(4) == AipaSmmuNoBank); /* 64..71 look free but are kept */
    CHECK(!smmu[0xc14 / 4] && !smmu[0x814 / 4]);
    reset(); smem[3] = 1; CHECK(fails(4) == AipaRefused);
    reset(); gsi[0x25040 / 4] = 9; CHECK(fails(5) == AipaUnsupported);
    reset(); gsi[0x25000 / 4] = 0; CHECK(fails(5) == AipaUnsupported);
    reset(); gsi[0x14480 / 4] = 2u << 20; CHECK(fails(5) == AipaRefused);
    reset(); stuck_channel = 7; CHECK(fails(5) == AipaTimeout);
    reset(); ipa[0x40 / 4] = 0x3fe0 / 8; CHECK(fails(6) == AipaUnsupported);
    reset(); ipa[0x40 / 4] = 1u << 16 | 0xa00; CHECK(fails(6) == AipaUnsupported);
    reset(); ipa[0] = 18; CHECK(fails(6) == AipaUnsupported);
    reset(); corrupt_guard = 0xb38; CHECK(fails(6) == AipaHardware && core.detail[0] == 0xb38);
    reset(); CHECK(aipa_start(&core, 7) == 0); aipa_modem_port(&core, 40);
    for (unsigned i = 0; i < 5; ++i) { CHECK(aipa_poll(&core, 9) == 0); now += 5000; }
    CHECK(sent_count == 5 && aipa_poll(&core, 9) == AipaTimeout);
    reset(); CHECK(aipa_start(&core, 7) == 0); aipa_modem_port(&core, 40); aipa_modem_port(&core, 0); CHECK(aipa_poll(&core, 9) == AipaNotReady);
    /* damaged messages before and after the handshake */
    srand(2);
    uint8_t m[256];
    for (unsigned i = 0; i < 200000; ++i) {
        if (!(i % 1000)) { reset(); CHECK(aipa_start(&core, 7) == 0); aipa_modem_port(&core, 40); deaf = 1; core.subscriber = 50; core.transaction = 9; core.notified = rand() & 1; }
        const uint32_t n = (uint32_t)rand() % 200;
        for (uint32_t k = 0; k < n; ++k) m[k] = (uint8_t)(rand() & rand());
        if (n > 7 && (i & 1)) { m[0] = i & 2 ? 0 : 2; m[3] = (uint8_t[]){ 0x23, 0x27, 0x35, 0x21, 0x24 }[i % 5]; m[4] = 0; m[5] = (uint8_t)(n - 7); m[6] = 0; }
        aipa_to_host(&core, 50, m, n); aipa_from_service(&core, 40, m, n);
    }
}

static uint8_t image[0x3000];
static int image_read(void *c, uint64_t at, void *to, size_t n) { (void)c; if (at > sizeof image || n > sizeof image - at) return -1; memcpy(to, image + at, n); return 0; }
static void put32(uint32_t at, uint32_t v) { memcpy(image + at, &v, 4); }
static void segment(unsigned i, uint32_t type, uint32_t off, uint32_t pa, uint32_t fsz, uint32_t msz, uint32_t flags)
{
    const uint32_t v[8] = { type, off, 0, pa, fsz, msz, flags, 4096 };
    for (unsigned k = 0; k < 8; ++k) put32(52 + 32 * i + 4 * k, v[k]);
}
static void firmware(uint32_t second)
{
    memset(image, 0, sizeof image);
    memcpy(image, "\177ELF\1\1\1", 7);
    put32(28, 52); image[40] = 52; image[42] = 32; image[44] = 4;
    segment(0, 0, 0, 0, 52 + 128, 0, 7u << 24);
    segment(1, 0, 0x1000, 0, 0x100, 0x1000, 2u << 24);
    segment(2, 1, 0x1100, 0, 0x200, 0x4000, 1u << 27);
    segment(3, 1, 0x1300, second, 0x100, 0x2000, 1u << 27);
    memset(image + 0x1100, 0x11, 0x200); memset(image + 0x1300, 0x22, 0x100);
}
static void firmware_test(void)
{
    static QcomMdtImage mdt;
    static uint8_t scratch[0xa000];
    CHECK(AIPA_FW_BASE == 0x9ea90000 && AIPA_FW_SIZE == 0xa000 && AIPA_FW_PAS == 15);
    firmware(0x8000);
    CHECK(aipa_firmware_stage(&mdt, sizeof image, image_read, NULL, scratch, sizeof scratch) == 0);
    CHECK(scratch[0] == 0x11 && scratch[0x1ff] == 0x11 && !scratch[0x200] && scratch[0x8000] == 0x22 && !scratch[0x8100]);
    firmware(0x9000); CHECK(aipa_firmware_stage(&mdt, sizeof image, image_read, NULL, scratch, sizeof scratch)); /* past the region */
    firmware(0x3000); CHECK(aipa_firmware_stage(&mdt, sizeof image, image_read, NULL, scratch, sizeof scratch)); /* overlap */
    firmware(0x8000); CHECK(aipa_firmware_stage(&mdt, sizeof image, image_read, NULL, scratch, 0x9fff));
}
/* The phone's own ipa_fws.* (never in git): argv[1] is its directory. */
static int piece_read(void *directory, unsigned piece, uint64_t offset, void *to, size_t n)
{
    char path[512];
    snprintf(path, sizeof path, "%s/ipa_fws.b%02u", (const char *)directory, piece);
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    const int ok = !fseek(f, (long)offset, SEEK_SET) && fread(to, 1, n, f) == n;
    fclose(f);
    return ok ? 0 : -1;
}
static uint8_t joined[0x10000];
static uint64_t joined_size;
static int joined_read(void *c, uint64_t at, void *to, size_t n) { (void)c; if (at > joined_size || n > joined_size - at) return -1; memcpy(to, joined + at, n); return 0; }
static void real_firmware(char *directory)
{
    static QcomMdtImage mdt;
    static uint8_t scratch[AIPA_FW_SIZE], want[AIPA_FW_SIZE], meta[0x10000], headers[512];
    char path[512];
    snprintf(path, sizeof path, "%s/ipa_fws.mdt", directory);
    FILE *f = fopen(path, "rb");
    CHECK(f && fread(headers, 1, sizeof headers, f) == sizeof headers);
    fclose(f);
    CHECK(aipa_firmware_join(headers, sizeof headers, piece_read, directory, joined, 0x100, &joined_size));
    CHECK(!aipa_firmware_join(headers, sizeof headers, piece_read, directory, joined, sizeof joined, &joined_size));
    CHECK(!aipa_firmware_stage(&mdt, joined_size, joined_read, NULL, scratch, sizeof scratch));
    /* every load segment straight from its piece file, at its physical address */
    unsigned loads = 0;
    for (unsigned i = 0; i < mdt.count; ++i) {
        const QcomMdtSegment *s = &mdt.segment[i];
        if (!s->load || !s->file_size) continue;
        loads++;
        CHECK(!piece_read(directory, i, 0, want + s->address, s->file_size));
    }
    CHECK(loads && !memcmp(want, scratch, sizeof want) && qcom_mdt_span(&mdt) <= AIPA_FW_SIZE);
    /* the metadata is the .mdt file itself: headers and hash segment */
    const uint64_t n = qcom_mdt_metadata_size(&mdt);
    static uint8_t mdtfile[0x10000];
    CHECK((f = fopen(path, "rb")));
    const size_t have = fread(mdtfile, 1, sizeof mdtfile, f);
    fclose(f);
    CHECK(n == have && !qcom_mdt_metadata(&mdt, joined_read, NULL, meta, sizeof meta) && !memcmp(meta, mdtfile, have));
    printf("PASS: real firmware, %u segments, span %#llx, metadata %llu\n", loads, (unsigned long long)qcom_mdt_span(&mdt), (unsigned long long)n);
}
int main(int argc, char **argv)
{
    if (argc > 1) { real_firmware(argv[1]); return 0; }
    CHECK((arena = aligned_alloc(4096, AIPA_DMA_BYTES)));
    good_path();
    failures();
    firmware_test();
    free(arena);
    puts("PASS: IPA core");
}
