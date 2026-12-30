/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host checks for the modem's pure code (ASan/UBSan): the state machine and its start conditions, hostile modem.mdt files, SMP2P items, the
 * EFS copy and RMTFS (a modem write never reaches storage), TFTP, QRTR, the memory layout and the shared rail votes. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ModemCore.h"
#include "ModemLayout.h"
#include "ModemQrtr.h"
#include "ModemRmtfs.h"
#include "ModemTftp.h"
#include "ModemFiles.h"
#include "QcomSmp2p.h"

static uint32_t seed = 1;
static uint32_t rnd(void) {seed = seed * 1664525u + 1013904223u; return seed >> 7 ^ seed << 11;}
static void put(uint8_t *p, uint64_t v, unsigned n) {while (n--) {*p++ = (uint8_t)v; v >>= 8;}}
static uint32_t get(const uint8_t *p) {return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;}

/* ---- layout ---- */
static void test_layout(void)
{
    /* every fixed physical range of stock (volcano-reserved-memory.dtsi), UEFI and this port's drivers that the new ranges must avoid */
    static const struct {const char *name; uint64_t pa, bytes;} used[] = {
        {"hyp", 0x80000000, 0xe00000}, {"xbl/cpucp/aop", 0x81600000, 0x700000}, {"smem", MODEM_SMEM_BASE, MODEM_SMEM_SIZE},
        {"ramoops", 0x81f20000, 0x200000}, {"pvmfw", 0x824a0000, 0x100000}, {"hyp db", 0x825a0000, 0x60000}, {"global sync", 0x82600000, 0x100000},
        {"tz stat", 0x82700000, 0x100000}, {"qdss", 0x82800000, 0x2000000}, {"mpss dtb", 0x99200000, 0x80000}, {"adsp dtb", 0x99280000, 0x80000},
        {"wpss", 0x9bb00000, 0x1900000}, {"video", 0x9d400000, 0x700000}, {"cdsp dtb", 0x9ea00000, 0x80000}, {"ipa fw", 0x9ea80000, 0x1a000},
        {"gpu microcode", 0x9ea9a000, 0x2000}, {"adsp", 0x9f300000, 0x2e00000}, {"demura", 0xa1300000, 0x2b00000}, {"wlan msa", 0xa6400000, 0xc00000},
        {"uefi", 0xa7000000, 0x3ca00000 - 0x1000000}, {"audio", 0xe6200000, 0x200000}, {"display", 0xe3940000, 0x2b00000}, {"gmu", 0xe6440000, 0x2000000},
        {"qtee/tags/tz", 0xe8900000, 0x5500000 + 0xc00000}, {"xnu", 0x800000000, 0x1fff00000}};
    const struct {uint64_t pa, bytes;} ours[] = {{MODEM_BASE, MODEM_SIZE}, {MODEM_RMTFS_PA, MODEM_RMTFS_SIZE}, {MODEM_META_PA, MODEM_META_SIZE},
        {MODEM_ASSIGN_PA, MODEM_ASSIGN_SIZE}, {WIFI_WINDOW_CLEAR, WIFI_WINDOW_CLEAR_BYTES}};
    for (unsigned i = 0; i < 5; ++i) {
        assert(!(ours[i].pa & 0x3fff) && ours[i].pa + ours[i].bytes <= 0x100000000ull);
        for (unsigned k = 0; k < sizeof used / sizeof used[0]; ++k)
            if (modem_overlap(ours[i].pa, ours[i].bytes, used[k].pa, used[k].bytes)) {printf("range %u meets %s\n", i, used[k].name); abort();}
        for (unsigned k = 0; k < i; ++k) assert(!modem_overlap(ours[i].pa, ours[i].bytes, ours[k].pa, ours[k].bytes));
    }
    assert(modem_owns(WIFI_WINDOW_DEFAULT, 48u << 20) && !modem_owns(WIFI_WINDOW_CLEAR, WIFI_WINDOW_CLEAR_BYTES) &&
           modem_owns(WIFI_WINDOW_CLEAR, WIFI_WINDOW_CLEAR_BYTES + 1) && !(WIFI_WINDOW_CLEAR & 0x1fffff));
    assert(MODEM_RMTFS_PA + MODEM_RMTFS_SIZE <= 0x9db00000ull + 0xf00000 && MODEM_ASSIGN_PA + MODEM_ASSIGN_SIZE <= 0x9eb00000ull + 0x800000);
}

/* ---- state machine ---- */
static void test_core(void)
{
    ModemCore c;
    for (uint32_t limit = 0; limit <= 16; ++limit) {
        modem_core_init(&c, limit);
        int stage = 1;
        while (stage <= ModemLoaded && modem_core_done(&c, stage)) ++stage;
        if (limit < ModemStarted) {
            assert((uint32_t)c.stage == (limit ? limit : 1) && !modem_may_start(&c));
            assert(!modem_core_done(&c, ModemStarted) && !c.running);
            continue;
        }
        assert(c.stage == ModemLoaded && modem_may_start(&c) && modem_core_done(&c, ModemStarted) && c.running && !modem_may_start(&c));
        assert(modem_core_brief(&c) == (limit < ModemServed));
    }
    /* no step can be skipped, and every missing condition blocks the start; the EFS copy first of all */
    for (unsigned missing = 0; missing < 7; ++missing) {
        modem_core_init(&c, 14);
        for (int s = 1; s <= ModemLoaded; ++s) assert(modem_core_done(&c, s));
        uint8_t *facts[7] = {&c.efs_ok, &c.image_ok, &c.smem_ok, &c.memory_ok, &c.rmtfs_ok, &c.rails_ok, &c.loaded_ok};
        *facts[missing] = 0;
        assert(!modem_may_start(&c) && !modem_core_done(&c, ModemStarted) && !c.running && c.stage == -ModemStarted);
    }
    modem_core_init(&c, 14);
    assert(modem_core_done(&c, 1) && modem_core_done(&c, 2) && !modem_core_done(&c, 4) && !modem_core_done(&c, 2) && c.stage == 2);
    modem_core_fail(&c, ModemEfsCopied, -34);
    modem_core_fail(&c, ModemSmem, -1);
    assert(c.stage == -3 && c.error == -34);
    for (int s = 1; s <= 14; ++s) assert(!modem_core_done(&c, s) && !modem_may_start(&c));
    /* SMP2P bits */
    modem_core_init(&c, 14);
    assert(!modem_core_slave(&c, 7));             /* stale bits before the start mean nothing */
    for (int s = 1; s <= ModemStarted; ++s) modem_core_done(&c, s);
    assert(!modem_core_slave(&c, 0) && modem_core_slave(&c, 2) == ModemEventReady && !modem_core_slave(&c, 2));
    assert(modem_core_slave(&c, 6) == ModemEventHandover && !modem_core_slave(&c, 6));
    assert(modem_core_slave(&c, 7) == ModemEventFatal && !modem_core_slave(&c, 7) && c.fatal && !modem_core_done(&c, ModemReady));
    modem_core_init(&c, 14);
    for (int s = 1; s <= ModemStarted; ++s) modem_core_done(&c, s);
    assert(modem_core_slave(&c, 3) == ModemEventFatal && !c.ready);   /* fatal wins over ready */
    modem_core_init(&c, 14);
    for (int s = 1; s <= ModemStarted; ++s) modem_core_done(&c, s);
    assert(modem_core_slave(&c, 2) == ModemEventReady);
    c.stopping = 1;
    assert(modem_core_slave(&c, 2 | 8) == ModemEventStopped && !modem_core_slave(&c, 2 | 8));

    RailVotes v = {0};
    assert(rail_votes_set(&v, "cx.lvl", 0, 384) == 384 && rail_votes_set(&v, "cx.lvl", 1, 384) == 384);
    assert(rail_votes_set(&v, "cx.lvl", 0, 0) == 384 && rail_votes_set(&v, "cx.lvl", 1, 0) == 0);   /* Wi-Fi's handover keeps the modem's CX */
    assert(rail_votes_set(&v, "mx.lvl", 0, 64) == 64 && v.count == 2);
    assert(rail_votes_set(&v, "cx.lvl", 8, 1) == -1 && rail_votes_set(&v, "", 0, 1) == -1 && rail_votes_set(&v, "longname", 0, 1) == -1);
    assert(!rail_votes_set(&v, "a", 0, 0) && !rail_votes_set(&v, "b", 0, 0) && !rail_votes_set(&v, "c", 0, 0) && !rail_votes_set(&v, "d", 0, 0) &&
           rail_votes_set(&v, "e", 0, 0) == -1);

    uint8_t mode[] = {0, 1, 0, 0x2e, 0, 4, 0, 1, 1, 0, 1};
    assert(!modem_radio_blocked(2, mode, sizeof mode));
    for (int allowed = 0; allowed < 3; ++allowed) for (int stage = 0; stage <= ModemStable; ++stage) for (int now = -1; now < 9; ++now) {
        ModemCore r = {0}; r.stage = stage;
        assert(modem_radio_want(&r, allowed, now) == -1);                             /* not running */
        r.running = 1;
        const int on = allowed == 1 && stage == ModemStable, want = modem_radio_want(&r, allowed, now);
        assert(want == (now == !on ? -1 : !on));                                     /* online only with the switch, and only when stable */
        r.fatal = 1; assert(modem_radio_want(&r, allowed, now) == -1);
    }
    for (unsigned m = 0; m < 256; ++m) {mode[10] = (uint8_t)m; assert(modem_radio_blocked(2, mode, sizeof mode) == (m != 1));}
    mode[10] = 1;
    for (uint32_t n = 0; n < sizeof mode; ++n) assert(modem_radio_blocked(2, mode, n));
    const uint8_t twice[] = {0, 1, 0, 0x2e, 0, 8, 0, 1, 1, 0, 1, 1, 1, 0, 0}, query[] = {0, 1, 0, 0x2d, 0, 0, 0};
    assert(modem_radio_blocked(2, twice, sizeof twice) && !modem_radio_blocked(2, query, 7) && !modem_radio_blocked(3, twice, sizeof twice));
}

/* ---- modem.mdt ---- */
struct file {const uint8_t *d; size_t n;};
static int file_read(void *c, uint64_t at, void *to, size_t n)
{
    const struct file *f = c;
    if (at > f->n || n > f->n - at) return -1;
    memcpy(to, f->d + at, n);
    return 0;
}
#define MDT 0x2000
static void make_mdt(uint8_t *f)
{
    memset(f, 0, MDT);
    memcpy(f, "\177ELF\2\1\1", 7);
    put(f + 32, 64, 8); put(f + 54, 56, 2); put(f + 56, 4, 2);
    static const struct {uint32_t type, flags; uint64_t off, pa, fs, ms;} ph[4] = {
        {0, 7u << 24, 0, 0, 64 + 4 * 56, 0}, {0, 2u << 24, 0x1000, 0, 0x300, 0x1000},
        {1, 1u << 27 | 5, 0x1400, 0x8ac00000, 0x200, 0x10000}, {1, 1u << 27 | 6, 0x1600, 0x8b000000, 0x100, 0xd000000}};
    for (unsigned i = 0; i < 4; ++i) {
        uint8_t *p = f + 64 + 56 * i;
        put(p, ph[i].type, 4); put(p + 4, ph[i].flags, 4); put(p + 8, ph[i].off, 8); put(p + 24, ph[i].pa, 8); put(p + 32, ph[i].fs, 8); put(p + 40, ph[i].ms, 8);
    }
}
static int check(const uint8_t *f, size_t n, QcomMdtImage *m)
{
    struct file file = {f, n};
    const int rc = qcom_mdt_parse(m, n, file_read, &file);
    return rc ? rc : modem_image_check(m, MODEM_BASE, MODEM_SIZE, MODEM_META_SIZE);
}
/* What the loader does with an accepted image, with its bounds asserted. */
static void use(const uint8_t *f, size_t n, const QcomMdtImage *m)
{
    struct file file = {f, n};
    const uint64_t bytes = qcom_mdt_metadata_size(m);
    assert(bytes <= MODEM_META_SIZE && qcom_mdt_span(m) <= MODEM_SIZE);
    uint8_t *meta = malloc(bytes);
    qcom_mdt_metadata(m, file_read, &file, meta, bytes);
    free(meta);
    for (uint32_t i = 0; i < m->count; ++i) {
        uint64_t at;
        if (!m->segment[i].load) continue;
        assert(!qcom_mdt_place(m, i, MODEM_BASE, MODEM_SIZE, &at));
        assert(at <= MODEM_SIZE && m->segment[i].memory_size <= MODEM_SIZE - at && m->segment[i].file_size <= m->segment[i].memory_size);
    }
}
static void test_mdt(void)
{
    static uint8_t f[MDT];
    QcomMdtImage m;
    make_mdt(f);
    assert(!check(f, MDT, &m) && m.relocatable && qcom_mdt_metadata_size(&m) == 64 + 224 + 0x300);
    use(f, MDT, &m);
    uint8_t *hash = f + 64 + 56, *s2 = f + 64 + 112, *s3 = f + 64 + 168;
#define BAD(where, value, size, want) do {make_mdt(f); put(where, value, size); const int rc = check(f, MDT, &m); if (rc != (want)) {printf("line %d: %d\n", __LINE__, rc); abort();}} while (0)
    BAD(hash + 32, 0, 8, ModemImageMetadata);
    BAD(hash + 32, MODEM_META_SIZE, 8, ModemImageMetadata);
    BAD(hash + 32, UINT64_MAX - 100, 8, ModemImageMetadata);          /* header + hash would wrap */
    BAD(s3 + 40, MODEM_SIZE, 8, ModemImageSpan);
    BAD(s3 + 24, 0x7fffffff0000ull, 8, ModemImageSpan);
    BAD(s3 + 24, 0x8ac08000, 8, ModemImageOverlap);
    BAD(s3 + 8, MDT - 0x80, 8, ModemImagePlace);                      /* data past the end of the file */
    BAD(s3 + 8, UINT64_MAX - 4, 8, ModemImagePlace);
    BAD(s3 + 40, 0x80, 8, QcomMdtBadHeaders);                         /* file size above memory size */
    BAD(s3 + 40, UINT64_MAX, 8, QcomMdtBadHeaders);
    BAD(f + 56, 65, 2, QcomMdtTooMany);
    BAD(f + 32, UINT64_MAX - 8, 8, QcomMdtBadHeaders);
    BAD(f, 0, 1, QcomMdtNotElf);
    make_mdt(f); put(s2 + 4, 5, 4); put(s3 + 4, 6, 4);                /* fixed addresses: inside, then outside the carveout */
    assert(!check(f, MDT, &m) && !m.relocatable);
    put(s2 + 24, 0x8ab00000, 8);
    assert(check(f, MDT, &m) == ModemImageSpan);
    unsigned accepted = 0;
    for (unsigned round = 0; round < 200000; ++round) {
        make_mdt(f);
        for (unsigned k = 1 + rnd() % 4; k; --k) {
            const uint32_t at = rnd() % (64 + 224);
            if (rnd() & 1) f[at] = (uint8_t)rnd();
            else {static const uint64_t edge[] = {0, 1, 0xffffffff, 0x7fffffffffffffffull, UINT64_MAX, 0x8ac00000, 0xe600000, 0x99200000};
                put(f + (at & ~7u), edge[rnd() % 8], 8);}
        }
        const size_t n = rnd() % 8 ? MDT : rnd() % MDT;
        uint8_t *exact = malloc(n ? n : 1);
        memcpy(exact, f, n);
        if (!check(exact, n, &m)) {use(exact, n, &m); ++accepted;}
        QcomMdtSplit split;
        qcom_mdt_split(&split, exact, n);
        free(exact);
    }
    assert(accepted > 100);
}

/* ---- SMP2P ---- */
static void test_smp2p(void)
{
    uint32_t *out = calloc(1, QCOM_SMP2P_ITEM_BYTES), *in = calloc(1, QCOM_SMP2P_ITEM_BYTES);
    QcomSmp2p p, remote;
    uint32_t value, changed;
    qcom_smp2p_init_out(&p, out, 0, MODEM_REMOTE_PID);
    assert(qcom_smp2p_add_entry(&p, "master-kernel") == 0 && qcom_smp2p_add_entry(&p, "ipa") == 1);
    assert(!memcmp(out + 5, "master-kernel\0\0", 16) && !memcmp(out + 10, "ipa\0\0\0\0\0", 8) && out[3] >> 16 == 2 && !out[9] && !out[14]);
    p.in = in;
    assert(!qcom_smp2p_service(&p, "slave-kernel", &value, &changed) && !value);    /* an empty item */
    qcom_smp2p_init_out(&remote, in, MODEM_REMOTE_PID, 0);
    qcom_smp2p_add_entry(&remote, "slave-kernel");
    qcom_smp2p_add_entry(&remote, "ipa");
    qcom_smp2p_update(&remote, 0, ~0u, 2);
    qcom_smp2p_service(&p, "slave-kernel", &value, &changed);
    assert(value == 2 && changed == 2 && qcom_smp2p_find_in(&p, "ipa") == 1);
    for (unsigned i = 0; i < 300000; ++i) {                                          /* a modem that writes anything into its item */
        for (unsigned k = 0; k < 4; ++k) in[rnd() % (QCOM_SMP2P_ITEM_BYTES / 4)] = rnd() & 1 ? rnd() : in[rnd() % 8];
        if (i % 3 == 0) {in[0] = QCOM_SMP2P_MAGIC; in[1] = (rnd() & 0xff00) | QCOM_SMP2P_VERSION; in[2] = MODEM_REMOTE_PID; in[3] = rnd() % 20 | rnd() % 20 << 16;}
        qcom_smp2p_service(&p, "slave-kernel", &value, &changed);
        if (!qcom_smp2p_check_in(in, 0, MODEM_REMOTE_PID)) {const int at = qcom_smp2p_find_in(&p, "ipa"); if (at >= 0) (void)qcom_smp2p_in_value(&p, at);}
        assert(out[0] == QCOM_SMP2P_MAGIC && out[3] >> 16 == 2);
    }
    free(out); free(in);
}

/* ---- EFS copy and RMTFS ---- */
struct disk {uint8_t *part[4], *golden[4]; uint32_t size[4]; int missing, fail_part, change, blank, no_memory; unsigned reads, live;};
static int d_find(void *c, const char *name, uint64_t *bytes)
{
    struct disk *d = c;
    static const char *const names[4] = {"modemst1", "modemst2", "fsg", "fsc"};
    for (int i = 0; i < 4; ++i) if (!strcmp(name, names[i])) {if (d->missing == i) return -3; *bytes = d->size[i]; return i;}
    abort();                                                                          /* persist or anything else must never be asked for */
}
static int d_read(void *c, int h, uint64_t at, void *to, uint32_t n)
{
    struct disk *d = c;
    d->reads++;
    assert(at <= d->size[h] && n <= d->size[h] - at && n <= MODEM_EFS_CHUNK && !(n & 4095));
    if (d->fail_part == h && at) return -6;
    memcpy(to, d->part[h] + at, n);
    if (d->change == h && d->reads % 7 == 0) ((uint8_t *)to)[n - 1] ^= 1;
    return 0;
}
static void *d_alloc(void *c, uint32_t n) {struct disk *d = c; if (d->no_memory && !--d->no_memory) return 0; d->live++; return malloc(n);}
static void d_free(void *c, void *p, uint32_t n) {(void)n; ((struct disk *)c)->live--; free(p);}
static void disk_unchanged(const struct disk *d) {for (int i = 0; i < 4; ++i) assert(!memcmp(d->part[i], d->golden[i], d->size[i]));}

static uint32_t message(uint8_t *b, uint16_t id, unsigned count, const uint8_t *types, const uint8_t *const *values, const uint32_t *sizes)
{
    uint32_t n = 7;
    for (unsigned i = 0; i < count; ++i) {b[n] = types[i]; put(b + n + 1, sizes[i], 2); memcpy(b + n + 3, values[i], sizes[i]); n += 3 + sizes[i];}
    b[0] = 0; put(b + 1, 9, 2); put(b + 3, id, 2); put(b + 5, n - 7, 2);
    return n;
}
static uint32_t iov(uint8_t *b, uint32_t caller, uint8_t dir, const uint32_t (*e)[3], unsigned count)
{
    uint8_t id[4], list[1 + 12 * 8];
    put(id, caller, 4);
    list[0] = (uint8_t)count;
    for (unsigned i = 0; i < count; ++i) for (unsigned k = 0; k < 3; ++k) put(list + 1 + 12 * i + 4 * k, e[i][k], 4);
    const uint8_t types[3] = {1, 2, 3}, *values[3] = {id, &dir, list};
    const uint32_t sizes[3] = {4, 1, 1 + 12 * count};
    return message(b, 3, 3, types, values, sizes);
}
static int serve(ModemRmtfs *r, uint32_t node, const uint8_t *b, uint32_t n, uint8_t *out)
{
    uint8_t *exact = malloc(n ? n : 1);
    memcpy(exact, b, n);
    const uint32_t k = modem_rmtfs_serve(r, node, exact, n, out, MODEM_RMTFS_ANSWER);
    free(exact);
    if (!k) return -1;
    assert(k <= MODEM_RMTFS_ANSWER && out[0] == 2 && out[7] == 2 && get(out + 5) % 65536 == k - 7);
    return out[10] | out[12] << 8;    /* 0: success */
}
static void open_file(ModemRmtfs *r, const char *path, int want)
{
    uint8_t b[128], out[MODEM_RMTFS_ANSWER];
    const uint8_t type = 1, *value = (const uint8_t *)path;
    const uint32_t size = (uint32_t)strlen(path);
    const int rc = serve(r, 0, b, message(b, 1, 1, &type, &value, &size), out);
    if (want) assert(!rc && get(out + 17) == (uint32_t)want);
    else assert(rc > 0);
}
static void test_rmtfs(void)
{
    struct disk d = {.missing = -1, .fail_part = -1, .change = -1};
    const uint32_t sizes[4] = {0x200000, 0x200000, 0x280000, 0x1000};
    for (int i = 0; i < 4; ++i) {
        d.size[i] = sizes[i]; d.part[i] = malloc(sizes[i]); d.golden[i] = malloc(sizes[i]);
        for (uint32_t k = 0; k < sizes[i]; ++k) d.part[i][k] = (uint8_t)rnd();
        memcpy(d.golden[i], d.part[i], sizes[i]);
    }
    const ModemEfsSource src = {&d, d_find, d_read, d_alloc, d_free};
    ModemEfs efs;
    ModemRmtfs r;
    uint32_t failed;
    const uint32_t shared_size = MODEM_RMTFS_SIZE, pa = MODEM_RMTFS_PA;
    uint8_t *shared = calloc(1, shared_size);
    /* no copy or a doubtful copy: no service, so modem_core never gets ModemEfsCopied */
#define REFUSED(field, value, want, part) do {d.field = value; assert(modem_efs_copy(&efs, &src, &failed) == (want) && !efs.complete && !d.live && failed == (part)); \
        assert(modem_rmtfs_init(&r, &efs, shared, pa, shared_size, 0) == -1); uint8_t q[7] = {0}, o[64]; assert(!modem_rmtfs_serve(&r, 0, q, 7, o, 64));} while (0)
    for (int i = 0; i < 4; ++i) {REFUSED(missing, i, ModemEfsMissing, (uint32_t)i); d.missing = -1;}
    for (int i = 0; i < 3; ++i) {REFUSED(fail_part, i, ModemEfsRead, (uint32_t)i); d.fail_part = -1;}
    d.reads = 0; REFUSED(change, 1, ModemEfsChanged, 1u); d.change = -1;
    for (int i = 1; i <= 5; ++i) {REFUSED(no_memory, i, ModemEfsMemory, i < 2 ? 0u : (uint32_t)i - 2); d.no_memory = 0;}
    REFUSED(size[3], 0, ModemEfsSize, 3u); REFUSED(size[3], 0x1200, ModemEfsSize, 3u); REFUSED(size[3], MODEM_EFS_MAX_BYTES + 4096, ModemEfsSize, 3u);
    d.size[3] = sizes[3];
    for (int i = 0; i < 3; ++i) memset(d.part[i], 0xff, sizes[i]);
    REFUSED(missing, -1, ModemEfsBlank, 3u);
    for (int i = 0; i < 3; ++i) memcpy(d.part[i], d.golden[i], sizes[i]);

    assert(!modem_efs_copy(&efs, &src, &failed) && efs.complete);
    for (int i = 0; i < 4; ++i) assert(efs.file[i].data != d.part[i] && !memcmp(efs.file[i].data, d.golden[i], sizes[i]));
    assert(modem_rmtfs_init(&r, &efs, shared, 0xffffff00, shared_size, 0) == -1);
    assert(!modem_rmtfs_init(&r, &efs, shared, pa, shared_size, 0));
    const unsigned reads = d.reads;
    uint8_t b[256], out[MODEM_RMTFS_ANSWER];
    const uint32_t first[1][3] = {{0, 0, 8}};
    assert(serve(&r, 0, b, iov(b, 1, 1, first, 1), out) > 0);            /* nothing is open yet */
    open_file(&r, "/boot/modem_fs1", 1); open_file(&r, "/boot/modem_fs2", 2); open_file(&r, "/boot/modem_fsg", 3); open_file(&r, "/boot/modem_fsc", 4);
    open_file(&r, "/boot/modem_fs", 0); open_file(&r, "/boot/modem_fs11", 0); open_file(&r, "/dev/block/sdf2", 0); open_file(&r, "", 0); open_file(&r, "persist", 0);

    /* a write by offset and one by address: the copy changes, storage does not */
    memset(shared, 0x5a, 4096); memset(shared + 0x10000, 0xa5, 4096);
    const uint32_t two[2][3] = {{0, 0, 8}, {sizes[0] / 512 - 8, pa + 0x10000, 8}};
    assert(!serve(&r, 0, b, iov(b, 1, 1, two, 2), out));
    assert(efs.file[0].data[0] == 0x5a && efs.file[0].data[sizes[0] - 1] == 0xa5);
    disk_unchanged(&d);
    memset(shared, 0, 4096);
    assert(!serve(&r, 0, b, iov(b, 1, 0, first, 1), out) && shared[4095] == 0x5a);  /* it reads its own write back */
    assert(!serve(&r, 0, b, message(b, 6, 0, 0, 0, 0), out));                         /* force sync goes nowhere */
    disk_unchanged(&d);

    /* out of range, wrong client, wrong direction, wrong length: refused whole, and nothing moves (not even the good first entry) */
    uint8_t *was[4];
    for (int i = 0; i < 4; ++i) {was[i] = malloc(sizes[i]); memcpy(was[i], efs.file[i].data, sizes[i]);}
    const uint32_t bad[][2][3] = {
        {{0, 0, 1}, {sizes[0] / 512, 0, 1}}, {{0, 0, 1}, {0xffffffff, 0, 1}}, {{0, 0, 1}, {0, shared_size, 1}}, {{0, 0, 1}, {0, shared_size - 256, 1}},
        {{0, 0, 1}, {0, 0, 0xffffffff}}, {{0, 0, 1}, {0xffffffff, 0xffffffff, 0xffffffff}}, {{0, 0, 1}, {0, pa + shared_size, 1}},
        {{0, 0, 1}, {0, 4, 1}}, {{0, 0, 1}, {0, 0xfffffff8, 1}}, {{0, 0, 1}, {0x800000, 0, 0x800000}}};
    memset(shared, 0x77, 8192);
    for (unsigned i = 0; i < sizeof bad / sizeof bad[0]; ++i) assert(serve(&r, 0, b, iov(b, 1, 1, bad[i], 2), out) > 0);
    const uint32_t callers[] = {0, 5, 0xffffffff, 0x80000001};
    for (unsigned i = 0; i < 4; ++i) assert(serve(&r, 0, b, iov(b, callers[i], 1, first, 1), out) > 0);
    assert(serve(&r, 7, b, iov(b, 1, 1, first, 1), out) > 0);                         /* another node */
    assert(serve(&r, 0, b, iov(b, 1, 2, first, 1), out) > 0);
    uint32_t n = iov(b, 1, 1, first, 1);
    b[n - 13] = 2;                                                                    /* more entries than bytes */
    assert(serve(&r, 0, b, n, out) > 0);
    for (int i = 0; i < 4; ++i) assert(!memcmp(was[i], efs.file[i].data, sizes[i]));
    disk_unchanged(&d);
    /* after all those errors a good write still changes the copy only; after close it is refused */
    assert(!serve(&r, 0, b, iov(b, 3, 1, first, 1), out) && efs.file[2].data[0] == 0x77);
    uint8_t id[4]; put(id, 3, 4);
    const uint8_t type = 1, *value = id; const uint32_t four = 4;
    assert(!serve(&r, 0, b, message(b, 2, 1, &type, &value, &four), out) && serve(&r, 0, b, iov(b, 3, 1, first, 1), out) > 0);
    assert(!serve(&r, 0, b, message(b, 4, 0, 0, 0, 0), out) && get(out + 17) == pa && !get(out + 21));
    open_file(&r, "/boot/modem_fsg", 3);
    /* anything at all from the modem */
    for (unsigned i = 0; i < 300000; ++i) {
        const uint32_t e[2][3] = {{rnd() % 6000, rnd() % 3 ? (rnd() % 0x280 << 12) : rnd(), rnd() % 9}, {rnd() % 6000, pa + (rnd() % 0x290 << 12), rnd() % 9}};
        n = iov(b, rnd() % 6, (uint8_t)(rnd() % 3), e, 2);
        if (rnd() & 1) b[rnd() % n] = (uint8_t)rnd();
        if (!(rnd() % 8)) n = rnd() % (n + 1);
        shared[rnd() % shared_size] = (uint8_t)rnd();
        serve(&r, rnd() % 16 ? 0 : 3, b, n, out);
    }
    disk_unchanged(&d);
    assert(d.reads == reads);                                                         /* serving never went back to storage at all */
    assert(r.writes > 1000 && r.refused > 1000);
    modem_efs_drop(&efs, &src);
    assert(!d.live && !efs.complete && !modem_rmtfs_serve(&r, 0, b, iov(b, 1, 1, first, 1), out, 64));
    for (int i = 0; i < 4; ++i) {free(was[i]); free(d.part[i]); free(d.golden[i]);}
    free(shared);
}

/* ---- TFTP ---- */
static struct {uint8_t d[4][MODEM_TFTP_BLOCK + 4]; uint32_t n[4], port, count;} sent;
static int t_send(void *c, uint32_t port, uint32_t node, uint32_t to, const uint8_t *d, uint32_t n)
{
    (void)c; (void)node; (void)to;
    assert(n <= MODEM_TFTP_BLOCK + 4);
    if (sent.count < 4) {memcpy(sent.d[sent.count], d, n); sent.n[sent.count] = n;}
    sent.count++; sent.port = port;
    return 0;
}
static void t_req(ModemTftp *t, uint8_t op, const char *rest, uint32_t n, uint32_t from)
{
    uint8_t *b = malloc(n + 2);
    b[0] = 0; b[1] = op; memcpy(b + 2, rest, n);
    sent.count = 0;
    modem_tftp_receive(t, 100, 0, from, b, n + 2, 1);
    free(b);
}
#define REQ(op, s, from) t_req(t, op, s, sizeof s, from)
static void t_ack(ModemTftp *t, uint32_t port, uint32_t from, uint32_t block)
{
    const uint8_t a[4] = {0, 4, (uint8_t)(block >> 8), (uint8_t)block};
    sent.count = 0;
    modem_tftp_receive(t, port, 0, from, a, 4, 1);
}
static uint8_t t_a[20000], t_b[5];
static const uint8_t *t_file(void *c, const char *name, uint32_t *size)
{
    (void)c;
    if (!strcmp(name, "modem_pr/a.mbn")) {*size = sizeof t_a; return t_a;}
    if (!strcmp(name, "modem_pr/empty.txt")) {*size = 0; return t_b;}
    if (!strcmp(name, "modem_pr/b.txt")) {*size = sizeof t_b; return t_b;}
    return 0;
}
static void test_tftp(void)
{
    ModemTftp *t = malloc(sizeof *t);
    for (uint32_t i = 0; i < sizeof t_a; ++i) t_a[i] = (uint8_t)rnd();
    for (uint32_t i = 0; i < sizeof t_b; ++i) t_b[i] = (uint8_t)rnd();
    modem_tftp_init(t, 100, t_send, t_file, 0);
    REQ(1, "/readonly/firmware/image/modem_pr/a.mbn\0octet\0blksize\0" "7680\0wsize\0" "10\0tsize\0" "0", 5);
    assert(sent.count == 1 && sent.d[0][1] == 6 && memmem(sent.d[0], sent.n[0], "tsize\0" "20000", 12) && memmem(sent.d[0], sent.n[0], "wsize\0" "4", 8));
    const uint32_t port = sent.port;
    t_ack(t, port, 6, 0); assert(!sent.count);                                        /* not this session's peer */
    t_ack(t, port, 5, 0);
    assert(sent.count == 3 && sent.n[0] == 7684 && sent.n[2] == 4 + 20000 - 15360 && !memcmp(sent.d[2] + 4, t_a + 15360, 20000 - 15360));
    t_ack(t, port, 5, 1); assert(sent.count == 2 && sent.d[0][3] == 2);               /* block 2 was lost */
    t_ack(t, port, 5, 3); assert(!sent.count && !t->session[0].used);
    REQ(1, "/readonly/firmware/image/modem_pr/b.txt\0octet\0rsize\0" "3\0seek\0" "1", 5);
    t_ack(t, sent.port, 5, 0); assert(sent.count == 1 && sent.n[0] == 7 && !memcmp(sent.d[0] + 4, t_b + 1, 3));
    modem_tftp_reset(t);
    REQ(1, "/readonly/firmware/image/../../etc/passwd\0octet", 5); assert(sent.d[0][1] == 5 && sent.d[0][3] == 1);
    REQ(1, "/readonly/firmware/image/modem_pr/empty.txt\0octet", 5); assert(sent.count == 1 && sent.d[0][1] == 3 && sent.n[0] == 4);   /* one empty block */
    t_ack(t, sent.port, 5, 1); assert(!t->session[0].used);
    REQ(1, "/private/var/x\0octet", 5); assert(sent.d[0][1] == 5);
    REQ(2, "/readonly/firmware/image/modem_pr/b.txt\0octet", 5); assert(sent.d[0][1] == 5 && sent.d[0][3] == 2);
    REQ(2, "/readwrite/mcfg.tmp\0octet", 5); assert(sent.d[0][1] == 5 && sent.d[0][3] == 2);
    REQ(1, "/readonly/firmware/image/modem_pr/b.txt\0octet\0seek\0" "6", 5); assert(sent.d[0][3] == 8);
    REQ(1, "/readwrite/server_check.txt\0octet", 5); assert(sent.d[0][3] == 1);
    REQ(2, "/readwrite/server_check.txt\0octet", 5); assert(sent.d[0][1] == 4);
    const uint8_t block[] = {0, 3, 0, 1, 'o', 'k'};
    modem_tftp_receive(t, sent.port, 0, 5, block, 6, 1); assert(t->probe_valid && t->probe_size == 2);
    REQ(1, "/readwrite/server_check.txt\0octet", 5); assert(sent.d[0][1] == 3 && sent.n[0] == 6);
    modem_tftp_poll(t, 1 + MODEM_TFTP_IDLE_MS); assert(!t->session[0].used);
    for (unsigned i = 0; i < 200000; ++i) {
        static const char base[] = "/readonly/firmware/image/modem_pr/a.mbn\0octet\0blksize\0" "512\0wsize\0" "3\0seek\0" "100\0rsize\0" "9999";
        uint8_t b[sizeof base + 2] = {0, (uint8_t)(1 + rnd() % 5)};
        memcpy(b + 2, base, sizeof base);
        for (unsigned k = rnd() % 4; k; --k) b[rnd() % sizeof b] = (uint8_t)rnd();
        if (i % 3 == 0) put(b + 2, rnd() % 40 << 8, 2);
        const uint32_t n = rnd() & 1 ? sizeof b : rnd() % sizeof b;
        uint8_t *exact = malloc(n ? n : 1); memcpy(exact, b, n);
        modem_tftp_receive(t, 100 + rnd() % 6, 0, rnd() % 6, exact, i % 3 || n < 4 ? n : 4, i * 100);
        modem_tftp_poll(t, i * 100);
        free(exact);
    }
    free(t);
}

/* ---- QRTR ---- */
static struct {uint32_t type, node, port, from, n, count, data, up, down; uint8_t body[64];} q_seen;
static int q_send(void *c, const uint8_t h[32], const void *body, uint32_t n)
{
    (void)c;
    q_seen.type = get(h + 4); q_seen.from = get(h + 12); q_seen.node = get(h + 24); q_seen.port = get(h + 28); q_seen.n = n; q_seen.count++;
    memcpy(q_seen.body, body, n < 64 ? n : 64);
    return 0;
}
static void q_data(void *c, uint32_t port, uint32_t node, uint32_t from, const uint8_t *b, uint32_t n)
{
    volatile uint8_t x = 0;
    (void)c; (void)port; (void)node; (void)from;
    for (uint32_t i = 0; i < n; ++i) x ^= b[i];
    q_seen.data++;
}
static void q_service(void *c, uint32_t s, uint32_t i, uint32_t n, uint32_t p, int up) {(void)c; (void)s; (void)i; (void)n; (void)p; if (up) q_seen.up++; else q_seen.down++;}
static uint32_t packet(uint8_t *b, uint32_t type, uint32_t node, uint32_t from, uint32_t confirm, uint32_t to, const uint32_t *w, uint32_t words)
{
    const uint32_t h[8] = {1, type, node, from, confirm, words * 4, 1, to};
    for (unsigned i = 0; i < 8; ++i) put(b + 4 * i, h[i], 4);
    for (unsigned i = 0; i < words; ++i) put(b + 32 + 4 * i, w[i], 4);
    return 32 + words * 4;
}
static void test_qrtr(void)
{
    const ModemQrtrOps ops = {0, q_send, q_data, q_service};
    static ModemQrtr q;
    uint8_t b[128];
    modem_qrtr_init(&q, &ops);
    assert(modem_qrtr_send(&q, 5, 0, 6, b, 4) == -1);                                 /* no link yet */
    assert(!modem_qrtr_publish(&q, 14, 1, 2) && !q_seen.count);
    modem_qrtr_link(&q, 1);
    assert(q_seen.type == QCOM_QRTR_HELLO && q_seen.node == QCOM_QRTR_NODE_BROADCAST && q_seen.port == QCOM_QRTR_PORT_CTRL);
    const uint32_t hello[5] = {2}, dms[5] = {4, 2, 1, 0, 33}, foreign[5] = {4, 2, 1, 9, 33};
    modem_qrtr_receive(&q, b, packet(b, 1, 0, 33, 1, 2, dms, 2)); assert(!q_seen.data);   /* data before the hello */
    modem_qrtr_receive(&q, b, packet(b, 2, 0, QCOM_QRTR_PORT_CTRL, 0, QCOM_QRTR_PORT_CTRL, hello, 5));
    assert(q.hello_received && q.remote == 0 && q_seen.type == 4 && get(q_seen.body + 4) == 14 && get(q_seen.body + 16) == 2);
    modem_qrtr_receive(&q, b, packet(b, 4, 0, QCOM_QRTR_PORT_CTRL, 0, QCOM_QRTR_PORT_CTRL, dms, 5));
    modem_qrtr_receive(&q, b, packet(b, 4, 0, QCOM_QRTR_PORT_CTRL, 0, QCOM_QRTR_PORT_CTRL, dms, 5));
    modem_qrtr_receive(&q, b, packet(b, 4, 0, QCOM_QRTR_PORT_CTRL, 0, QCOM_QRTR_PORT_CTRL, foreign, 5));
    assert(q_seen.up == 1 && q.servers == 1 && modem_qrtr_service_at(&q, 0, 33) == 2 && !modem_qrtr_service_at(&q, 0, 34));
    modem_qrtr_receive(&q, b, packet(b, 1, 0, 33, 1, 2, dms, 2));
    assert(q_seen.data == 1 && q_seen.type == QCOM_QRTR_RESUME_TX && q_seen.node == 0 && q_seen.port == 33 && q_seen.from == 2 &&
           get(q_seen.body + 4) == 1 && get(q_seen.body + 8) == 2);
    static uint8_t big[MODEM_QRTR_MAX_PACKET];
    assert(!modem_qrtr_send(&q, 5, 0, 33, big, MODEM_QRTR_MAX_PACKET - 32) && modem_qrtr_send(&q, 5, 0, 33, big, MODEM_QRTR_MAX_PACKET - 31) == -1);
    modem_qrtr_link(&q, 0);
    assert(q_seen.down == 1 && !q.servers);
    modem_qrtr_link(&q, 1);
    for (unsigned i = 0; i < 300000; ++i) {
        uint32_t w[5] = {rnd() % 9, rnd() % 200, rnd() % 3, rnd() % 2, rnd() % 200};
        uint32_t n = packet(b, w[0], rnd() % 2, rnd() % 50, rnd() % 2, rnd() % 5, w, 5);
        if (rnd() & 1) b[rnd() % n] = (uint8_t)rnd();
        if (!(rnd() % 4)) n = rnd() % (n + 1);
        uint8_t *exact = malloc(n ? n : 1); memcpy(exact, b, n);
        modem_qrtr_receive(&q, exact, n);
        free(exact);
        assert(q.servers <= MODEM_QRTR_SERVICES && q_seen.up - q_seen.down == q.servers);
    }
}

/* ---- firmware files: a FAT16 volume (argv[1], made by mkfs.fat and mcopy) stands for modem_b ---- */
static uint8_t *disk; static uint32_t disk_blocks; static unsigned asked, broken; static long f_live;
static int f_find(const char *name, uint32_t *lun, uint64_t *first, uint64_t *blocks)
{
    ++asked;
    assert(!strcmp(name, "modem_a") || !strcmp(name, "modem_b"));                     /* no other partition is ever named */
    if (strcmp(name, "modem_b")) return 0;
    *lun = 4; *first = 1000; *blocks = disk_blocks;
    return 1;
}
static int f_read(uint32_t lun, uint64_t block, uint32_t blocks, void *to)
{
    assert(lun == 4 && block >= 1000 && blocks && blocks <= disk_blocks && block - 1000 <= disk_blocks - blocks);   /* inside the partition */
    if (broken && rnd() % 100 < broken) return 0;
    memcpy(to, disk + (block - 1000) * 4096, blocks * 4096ull);
    return 1;
}
static void *f_allocate(uint32_t n) {++f_live; return malloc(n);}
static void f_release(void *p, uint32_t n) {(void)n; --f_live; free(p);}
static void test_files(const char *path)
{
    static const ModemFilesSource source = {f_find, f_read, f_allocate, f_release};
    FILE *in = fopen(path, "rb");
    assert(in && !fseek(in, 0, SEEK_END));
    const size_t n = (size_t)ftell(in); rewind(in);
    disk = malloc(n); disk_blocks = (uint32_t)(n / 4096);
    assert(fread(disk, 1, n, in) == n); fclose(in);
    ModemFiles *f = malloc(sizeof *f);
    uint32_t size = 0; uint64_t whole = 0;
    assert(!modem_files_open(f, &source) && asked == 2);
    const uint8_t *one = modem_files_get(f, "modem_pr/a long directory/One File.txt", &size);
    assert(one && size == 5 && !memcmp(one, "hello", 5) && one == modem_files_get(f, "MODEM_PR/A Long Directory/one file.TXT", &size) && f->count == 1);
    assert(!modem_files_get(f, "modem_pr", &size) && !modem_files_get(f, "", &size) && !modem_files_get(f, "../secret.txt", &size) &&
           !modem_files_get(f, "modem_pr/../../secret.txt", &size) && !modem_files_get(f, "modem_pr/none", &size));
    size = 9; assert(modem_files_get(f, "modem_pr/empty.txt", &size) && !size && f->count == 1);
    char big[400]; memset(big, 'a', sizeof big - 1); big[sizeof big - 1] = 0;
    assert(!modem_files_get(f, big, &size));
    if (!modem_files_image(f, &whole)) {                                              /* the image, compared by the caller */
        uint8_t *joined = malloc(whole);
        assert(!modem_files_read(f, 0, joined, whole) && modem_files_read(f, whole, joined, 1));
        QcomMdtImage image;
        assert(!qcom_mdt_parse(&image, whole, modem_files_read, f));
        FILE *out = fopen("joined.bin", "wb"); assert(out && fwrite(joined, 1, whole, out) == whole); fclose(out);
        free(joined);
    }
    modem_files_close(f); assert(!f_live && !modem_files_get(f, "modem_pr/a", &size) && modem_files_read(f, 0, big, 1));
    uint8_t *good = malloc(n); memcpy(good, disk, n);
    for (unsigned i = 0; i < 3000; ++i) {                                             /* damaged volumes and failing reads */
        const size_t meta = n < 400000 ? n : 400000;
        for (unsigned k = 1 + rnd() % 30; k; --k) disk[rnd() % (k & 1 ? 512 : meta)] = (uint8_t)rnd();
        broken = i % 4 == 0 ? 5 : 0;
        if (!modem_files_open(f, &source)) {
            (void)modem_files_get(f, "modem_pr/a long directory/one file.txt", &size);
            if (!modem_files_image(f, &whole)) {uint8_t some[64]; (void)modem_files_read(f, rnd() % (whole + 64), some, sizeof some);}
        }
        modem_files_close(f); assert(!f_live);
        memcpy(disk, good, meta);
    }
    free(good); free(disk); free(f);
}

int main(int argc, char **argv)
{
    if (argc > 1) {test_files(argv[1]); puts("ok firmware files: only modem_a/modem_b named, 3000 damaged volumes"); return 0;}
    test_layout(); puts("ok layout: no shared range");
    test_core(); puts("ok state machine, stage limits, start conditions, rail votes, radio filter");
    test_mdt(); puts("ok modem.mdt: 200000 damaged images");
    test_smp2p(); puts("ok smp2p: 300000 damaged items");
    test_rmtfs(); puts("ok efs and rmtfs: storage unchanged after every write, error and 300000 random requests");
    test_tftp(); puts("ok tftp: 200000 random packets");
    test_qrtr(); puts("ok qrtr: 300000 random packets");
    return 0;
}
