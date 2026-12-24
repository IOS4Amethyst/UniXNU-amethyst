/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host tests for amethyst's Bluetooth: the board's decisions, the clock code, and the whole path btqca -> H4/IBS core -> GENI UART against a
 * WCN6750 model behind fake UART registers. The model answers correctly, wrongly, late or not at all; random bytes and random files follow.
 * Linked with drivers/QcaBluetooth (GPL-2.0-only parts), so this program is not for distribution as BSD code. */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include "qbt.h"
#include "qbt_geni.h"
#include "qbt_geni_regs.h"
#include "AmethystBtPolicy.h"
#include "AmethystBtUart.h"
static unsigned checks;
#define CHECK(x) do {if (!(x)) {fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); exit(1);} ++checks;} while (0)
static uint32_t seed = 1;
static uint32_t rnd(void) {seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5; return seed;}

/* GCC */
struct gcc {uint32_t r[0x80000 / 4]; unsigned writes, stuck; uint32_t last_vote;};
static struct gcc gcc;
static uint32_t gcc_rd(void *c, uint32_t r) {
    struct gcc *g = c;
    if (r == 0) return g->stuck & 1 ? 0 : (g->r[AMETHYST_GCC_GPLL0_VOTE / 4] & 1) << 31;
    if (r == AMETHYST_GCC_S4_CBCR) return g->stuck & 2 || !(g->r[AMETHYST_GCC_VOTE / 4] >> 8 & 1) ? 1u << 31 : 1;
    return g->r[r / 4];
}
static void gcc_wr(void *c, uint32_t r, uint32_t v) {
    struct gcc *g = c;
    /* Only this SE's clock source and the two vote registers may ever be written. */
    CHECK((r >= AMETHYST_GCC_S4_RCG && r <= AMETHYST_GCC_S4_RCG + 0x14) || r == AMETHYST_GCC_VOTE || r == AMETHYST_GCC_GPLL0_VOTE);
    ++g->writes;
    if (r == AMETHYST_GCC_S4_RCG && !(g->stuck & 4)) v &= ~1u;
    g->r[r / 4] = v;
}
static void no_delay(void *c, unsigned us) {(void)c; (void)us;}
static const struct amethyst_bt_gcc gcc_ops = {&gcc, gcc_rd, gcc_wr, no_delay};

static void test_clock(void) {
    const uint32_t others = 1u << 9 | 1u << 4 | 1u << 30;   /* audio SE5, haptics SE0, another user */
    uint32_t hz = 0;
    memset(&gcc, 0, sizeof gcc);
    gcc.r[AMETHYST_GCC_VOTE / 4] = others | 0xf;
    gcc.r[AMETHYST_GCC_GPLL0_VOTE / 4] = 0x11;
    CHECK(!amethyst_bt_uart_clocked(&gcc_ops) && !gcc.writes);
    CHECK(!amethyst_bt_uart_clock(&gcc_ops, true) && gcc.writes == 1);   /* the PLL vote was there already */
    CHECK(gcc.r[AMETHYST_GCC_VOTE / 4] == (others | 0x10f) && amethyst_bt_uart_clocked(&gcc_ops));
    CHECK(!amethyst_bt_uart_clock(&gcc_ops, true) && gcc.writes == 1);
    CHECK(!amethyst_bt_uart_source(&gcc_ops, 115200, &hz) && hz == 7372800);
    CHECK((gcc.r[(AMETHYST_GCC_S4_RCG + 8) / 4] & 0xffff) == 384 && (gcc.r[(AMETHYST_GCC_S4_RCG + 16) / 4] & 0xffff) == (~15625u & 0xffff));
    CHECK(!amethyst_bt_uart_source(&gcc_ops, 3200000, &hz) && hz == 51200000);
    CHECK((uint64_t)300000000 * 64 / 375 == 51200000 && (uint64_t)300000000 * 384 / 15625 == 7372800);
    CHECK(amethyst_bt_uart_source(&gcc_ops, 4000000, &hz) == -EINVAL);
    CHECK(!amethyst_bt_uart_clock(&gcc_ops, false) && gcc.r[AMETHYST_GCC_VOTE / 4] == (others | 0xf));
    CHECK(gcc.r[AMETHYST_GCC_GPLL0_VOTE / 4] == 0x11);
    gcc.stuck = 1; CHECK(amethyst_bt_uart_clock(&gcc_ops, true) == -ETIMEDOUT && gcc.r[AMETHYST_GCC_VOTE / 4] == (others | 0xf));
    gcc.stuck = 2; CHECK(amethyst_bt_uart_clock(&gcc_ops, true) == -ETIMEDOUT);
    gcc.stuck = 4; CHECK(amethyst_bt_uart_source(&gcc_ops, 115200, &hz) == -ETIMEDOUT);
    gcc.stuck = 0;
}

static void test_policy(void) {
    CHECK(amethyst_bt_gate(5, 7, 7, 7, true, false) == AmethystBtGo && amethyst_bt_gate(5, 7, 8, 7, true, false) == AmethystBtGo);
    CHECK(amethyst_bt_gate(0, 7, 8, 7, true, false) == AmethystBtNoWifi && amethyst_bt_gate(5, -3, 0, 7, true, false) == AmethystBtNoWifi);
    CHECK(amethyst_bt_gate(5, 7, -6, 7, true, false) == AmethystBtNoWifi);
    for (int s = 0; s < 7; ++s) CHECK(amethyst_bt_gate(5, 7, s, 7, true, false) == AmethystBtWait && amethyst_bt_gate(5, s, 8, 7, true, false) == AmethystBtWait);
    CHECK(amethyst_bt_gate(5, 7, 8, 7, true, true) == AmethystBtWait);
    for (int r = 0; r < 7; ++r) CHECK(amethyst_bt_gate(5, 7, 8, r, true, false) == AmethystBtNoRails);
    CHECK(amethyst_bt_gate(5, 7, 8, 0x107, true, false) == AmethystBtNoRails && amethyst_bt_gate(5, 7, 8, 7, false, false) == AmethystBtNoWlanEnable);

    CHECK(amethyst_bt_file_kind("qca/msbtfw12.mbn") == AmethystBtFileElf && amethyst_bt_file_kind("qca/msbtfw0a.tlv") == AmethystBtFilePatch);
    CHECK(amethyst_bt_file_kind("qca/msnv12.bin") == AmethystBtFileNvm);
    static const char *const bad[] = {"", "qca/", "msnv12.bin", "qca/hmtbtfw20.tlv", "qca/msnv1.bin", "qca/msnvzz.bin", "qca/msnv12.b0", "qca/msbtfw12.mbn/",
        "qca/../msnv12.bin", "qca/msbtfw12.elf", "qca/msbtfwAB.mbn", "qca/msbtfw12.mbn1234567890123456789012345678901234567890"};
    for (unsigned i = 0; i < sizeof bad / sizeof *bad; ++i) CHECK(!amethyst_bt_file_kind(bad[i]));
    CHECK(!amethyst_bt_file_kind(NULL));

    uint8_t a[6], b[6], serial[4] = {1, 2, 3, 4}, zero[8] = {0};
    CHECK(!amethyst_bt_address(zero, 8, a) && !amethyst_bt_address(NULL, 4, a) && !amethyst_bt_address(serial, 0, a));
    CHECK(amethyst_bt_address(serial, 4, a) && amethyst_bt_address(serial, 4, b) && !memcmp(a, b, 6));
    serial[0] = 2; CHECK(amethyst_bt_address(serial, 4, b) && memcmp(a, b, 6));
    for (unsigned i = 1; i < 300000; ++i) {
        CHECK(amethyst_bt_address((const uint8_t *)&i, sizeof i, a));
        CHECK(qbt_address_usable(a) && (a[0] & 3) == 2);
    }
    static const uint8_t refuse[][6] = {{0}, {0, 0, 0, 0, 0x5a, 0xad}, {0xff, 0xff, 0xff, 0xff, 0xff, 0xff}, {0x02, 1, 2, 0x9e, 0x8b, 0x33}, {2, 1, 1, 0, 0, 0}};
    for (unsigned i = 0; i < 5; ++i) CHECK(!qbt_address_usable(refuse[i]));
    CHECK(amethyst_bt_socinfo_ok(0x13, 200) && amethyst_bt_socinfo_ok(10, 100) && !amethyst_bt_socinfo_ok(9, 200) && !amethyst_bt_socinfo_ok(0x13, 99));
    CHECK(!amethyst_bt_socinfo_ok(0xffffffff, 200));
}

/* The WCN6750 behind the UART: whole commands in, replies out with a delay; the UART's registers as qbt_geni.c uses them. */
enum {Good, Silent, Garbage, BadVersion, Refuses, DmaError, Overlong, Flood, Modes};
struct world {
    struct qbt *q;
    struct qbt_geni g;
    uint32_t reg[0x3000 / 4];
    _Alignas(64) uint8_t tx[QBT_GENI_TX_SIZE], rx[QBT_GENI_RX_COUNT][QBT_GENI_RX_SIZE];
    uint64_t now;
    uint8_t in[8192], out[8192];
    unsigned in_n, out_n, mode, baud, chip_baud, downloads, resets, wrote_address, gets;
    uint8_t set_address[6], own[6];
    bool rx_armed, active, masked, elf_missing;
    unsigned rx_index;
    const uint8_t *file[3];
    size_t file_n[3];
    uint8_t stack[65536];
    unsigned stack_n;
    unsigned live;
};
static struct world w;
static void reply(const uint8_t *p, unsigned n) {if (w.out_n + n <= sizeof w.out) {memcpy(w.out + w.out_n, p, n); w.out_n += n;}}
static void complete(unsigned op, const uint8_t *p, unsigned n) {
    uint8_t e[260] = {4, 0x0e, (uint8_t)(n + 3), 1, (uint8_t)op, (uint8_t)(op >> 8)};
    memcpy(e + 6, p, n);
    reply(e, n + 6);
}
static void command(const uint8_t *p) {
    const unsigned op = p[1] | p[2] << 8;
    const uint8_t *a = p + 4;
    uint8_t r[64] = {0};
    if (w.mode == Silent) return;
    if (w.mode == Garbage) {uint8_t g[40]; for (unsigned i = 0; i < sizeof g; ++i) g[i] = (uint8_t)rnd(); reply(g, sizeof g); return;}
    if (w.mode == Flood) {for (unsigned i = 0; i < 30; ++i) {uint8_t e[] = {4, 0xff, 3, 1, 2, 3}; reply(e, sizeof e);} return;}
    if (w.mode == Overlong) {uint8_t e[258] = {4, 0x0e, 255, 1, p[1], p[2]}; reply(e, sizeof e); return;}
    if (w.mode == Refuses && op != 0xfc00) {r[0] = 0x0c; complete(op, r, 1); return;}
    if (op == 0xfc48) {CHECK(a[0] == 17); w.chip_baud = 3200000; const uint8_t e[] = {4, 0x0e, 4, 1, 0x48, 0xfc, 0}; reply(e, sizeof e); return;}
    if (op == 0xfc00) {
        r[1] = a[0];
        if (a[0] == 0x19) {
            /* status, cresp 0, rtype 0x19, then product, patch, rom, soc; rom 0x0100 and soc 0x...12 give "12". */
            const uint8_t v[] = {0, 0x19, 0, 0x13, 0, 0, 0, 1, 0, 0x00, 0x01, 0x02, 0x00, 0x0d, 0x40};
            memcpy(r, v, sizeof v);
            if (w.mode == BadVersion) r[9] = r[10] = 0;
            complete(op, r, sizeof v);
        } else if (a[0] == 0x1e) {
            ++w.downloads;
            r[1] = 0x1e;
            complete(op, r, 2);
        } else if (a[0] == 0x20) {const uint8_t v[] = {0, 0x20, 4, 'T', 'E', 'S', 'T'}; complete(op, v, sizeof v);}
        else {complete(op, r, 2);}
        return;
    }
    if (op == 0x0c03) ++w.resets;
    if (op == 0x1009) {for (unsigned i = 0; i < 6; ++i) r[1 + i] = w.own[5 - i]; complete(op, r, 7); return;}
    if (op == 0xfc14) {++w.wrote_address; for (unsigned i = 0; i < 6; ++i) w.set_address[i] = a[i];}
    complete(op, r, 1);
}
static void chip_rx(const uint8_t *p, unsigned n) {
    if (w.baud != w.chip_baud) return;   /* noise at the wrong rate */
    for (unsigned i = 0; i < n; ++i) {
        if (!w.in_n && p[i] >= 0xfc) {if (p[i] == 0xfd) {const uint8_t ack = 0xfc; reply(&ack, 1);} continue;}
        w.in[w.in_n++] = p[i];
        CHECK(w.in[0] == 1);
        if (w.in_n >= 4 && w.in_n == w.in[3] + 4u) {command(w.in); w.in_n = 0;}
    }
}
static uint32_t reg_rd(void *c, uint32_t r) {(void)c; CHECK(r < 0x3000 && !(r & 3)); return w.reg[r / 4];}
static void reg_wr(void *c, uint32_t r, uint32_t v) {
    (void)c;
    CHECK(r < 0x3000 && !(r & 3));
    if (r == G_M_CLEAR) w.reg[G_M_IRQ / 4] &= ~v;
    else if (r == G_S_CLEAR) w.reg[G_S_IRQ / 4] &= ~v;
    else if (r == G_TX_CLEAR) w.reg[G_TX_IRQ / 4] &= ~v;
    else if (r == G_RX_CLEAR) w.reg[G_RX_IRQ / 4] &= ~v;
    else w.reg[r / 4] = v;
    if (r == G_S_CMD) w.reg[G_STATUS / 4] |= G_S_ACTIVE;
    if (r == G_S_CTRL) {w.reg[G_STATUS / 4] &= ~G_S_ACTIVE; w.reg[G_RX_IRQ / 4] |= G_EOT; w.reg[G_RX_LEN_IN / 4] = 0; w.rx_armed = false;}
    if (r == G_RX_DMA_LEN) {w.rx_armed = true; w.rx_index = w.g.rx_active;}
    if (r == G_TX_DMA_LEN) {
        CHECK(v && v <= QBT_GENI_TX_SIZE);
        if (w.mode == DmaError && w.downloads > 1) {w.reg[G_TX_IRQ / 4] |= G_DMA_ERROR; return;}
        w.reg[G_TX_IRQ / 4] |= G_DONE;
        chip_rx(w.tx, v);
    }
}
static void deliver(void) {
    if (!w.rx_armed || !w.out_n) return;
    unsigned n = 1 + rnd() % 300;
    if (n > w.out_n) n = w.out_n;
    memcpy(w.rx[w.rx_index], w.out, n);
    memmove(w.out, w.out + n, w.out_n - n);
    w.out_n -= n;
    w.rx_armed = false;
    w.reg[G_RX_LEN_IN / 4] = n;
    w.reg[G_RX_IRQ / 4] |= G_DONE;
}
static void nothing(void *c) {(void)c;}
static void no_sync(void *c, const struct qbt_dma_buffer *b, size_t n, bool d, bool t) {(void)c; (void)d; (void)t; CHECK(n <= b->capacity);}
static uint64_t now(void *c) {(void)c; return w.now;}
static void mask(void *c, bool m) {(void)c; w.masked = m;}
static size_t to_core(void *c, const uint8_t *p, size_t n) {(void)c; return qbt_receive(w.q, p, n);}
static void *alloc(void *c, size_t n) {(void)c; ++w.live; return malloc(n);}
static void drop(void *c, void *p, size_t n) {(void)c; (void)n; --w.live; free(p);}
static size_t wr(void *c, const uint8_t *p, size_t n) {(void)c; return qbt_geni_write(&w.g, p, n);}
static bool drained(void *c) {(void)c; return qbt_geni_drained(&w.g);}
static int flow(void *c, bool on) {(void)c; qbt_geni_set_flow(&w.g, on); return 0;}
static int clock_(void *c, bool on) {(void)c; (void)on; return 0;}
static void pump(void *c) {
    (void)c;
    deliver();
    (void)qbt_geni_service(&w.g);
    if (w.g.state == QBT_GENI_FAILED) qbt_fail(w.q, w.g.error);
}
static void wait_until(void *c, uint64_t t) {(void)c; const uint64_t step = w.now + 1000000; w.now = t < step && t > w.now ? t : step;}
static int speed(void *c, uint32_t baud) {
    (void)c;
    uint32_t hz = 0;
    int e = qbt_geni_quiesce(&w.g);
    for (unsigned i = 0; e && i < 50; ++i) {pump(NULL); w.now += 1000000; e = w.g.state == QBT_GENI_STOPPED ? 0 : -EIO;}
    if (!e) e = amethyst_bt_uart_source(&gcc_ops, baud, &hz);
    if (!e) e = qbt_geni_set_rate(&w.g, baud, hz, 16);
    if (!e) e = qbt_geni_resume(&w.g);
    if (!e) w.baud = baud;
    return e;
}
static size_t stack(void *c, const uint8_t *p, size_t n) {
    (void)c;
    const size_t room = sizeof w.stack - w.stack_n;
    if (n > room) n = room;
    memcpy(w.stack + w.stack_n, p, n);
    w.stack_n += (unsigned)n;
    return n;
}
static int fw_get(void *c, const char *name, const uint8_t **d, size_t *n) {
    (void)c;
    const int kind = amethyst_bt_file_kind(name);
    CHECK(kind);
    ++w.gets;
    if (kind == AmethystBtFileElf && w.elf_missing) return -ENOENT;
    if (!w.file[kind - 1]) return -ENOENT;
    if (!amethyst_bt_file_ok(kind, w.file[kind - 1], w.file_n[kind - 1])) return -EINVAL;
    *d = w.file[kind - 1]; *n = w.file_n[kind - 1];
    return 0;
}
static void fw_put(void *c, const uint8_t *d, size_t n) {(void)c; (void)d; (void)n;}
static void start(unsigned mode) {
    memset(&w, 0, sizeof w);
    w.mode = mode;
    w.baud = w.chip_baud = 115200;
    w.now = 1000000000;
    w.reg[G_FW_REV / 4] = 0x200;
    w.reg[G_HW_PARAM1 / 4] = 16u << 16;
    const struct qbt_platform p = {.allocate = alloc, .release = drop, .now_ns = now, .uart_write = wr, .uart_drained = drained, .uart_speed = speed,
        .uart_flow = flow, .clock = clock_, .pump = pump, .wait_until = wait_until, .receive = stack, .firmware_get = fw_get, .firmware_put = fw_put};
    w.q = qbt_create(&p);
    CHECK(w.q);
    const struct qbt_geni_ops ops = {.read = reg_rd, .write = reg_wr, .barrier = nothing, .sync = no_sync, .now_ns = now, .irq_mask = mask,
        .wake_worker = nothing, .receive = to_core};
    const struct qbt_dma_buffer tx = {w.tx, 0x100000, sizeof w.tx};
    struct qbt_dma_buffer rx[QBT_GENI_RX_COUNT];
    for (unsigned i = 0; i < QBT_GENI_RX_COUNT; ++i) rx[i] = (struct qbt_dma_buffer){w.rx[i], 0x200000 + i * 4096, sizeof w.rx[i]};
    CHECK(!qbt_geni_prepare(&w.g, &ops, &tx, rx) && !qbt_geni_set_rate(&w.g, 115200, 7372800, 16) && !qbt_geni_start(&w.g));
}
static void finish(void) {qbt_destroy(w.q); CHECK(!w.live);}
static uint8_t elf[5000], tlv[600], nvm[64];
static const uint8_t mine[6] = {0x02, 0x11, 0x22, 0x33, 0x44, 0x55}, placeholder[6] = {0x02, 0xaa, 0xbb, 0xcc, 0xdd, 0xee};
static void files(void) {
    for (unsigned i = 0; i < sizeof elf; ++i) elf[i] = (uint8_t)i;
    memcpy(elf, "\x7f" "ELF\x01\x01\x01", 7);
    memset(tlv, 0, sizeof tlv);
    tlv[0] = 1; tlv[1] = (sizeof tlv - 4) & 255; tlv[2] = (sizeof tlv - 4) >> 8;
    /* tag 2 (address), tag 17 (transport), tag 27 (sleep): 12-byte tag headers */
    memset(nvm, 0, sizeof nvm);
    unsigned at = 4;
    nvm[at] = 2; nvm[at + 2] = 6; for (unsigned i = 0; i < 6; ++i) nvm[at + 12 + i] = placeholder[5 - i];
    at += 18; nvm[at] = 17; nvm[at + 2] = 3; at += 15; nvm[at] = 27; nvm[at + 2] = 1; at += 13;
    nvm[0] = 2; nvm[1] = (uint8_t)(at - 4);
}
static void give_files(void) {w.file[0] = elf; w.file_n[0] = sizeof elf; w.file[1] = tlv; w.file_n[1] = sizeof tlv; w.file[2] = nvm; w.file_n[2] = sizeof nvm;}

static void test_bringup(void) {
    struct qbt_info info;
    start(Good);
    CHECK(!qbt_identify(w.q));
    qbt_get_info(w.q, &info);
    CHECK(info.state == 0 && info.soc == 0x400d0002 && info.rom == 0x0100 && !w.downloads && !w.gets && w.baud == 115200);
    finish();
    for (unsigned variant = 0; variant < 3; ++variant) {
        start(Good);
        give_files();
        w.elf_missing = variant == 1;
        memcpy(w.own, placeholder, 6);
        if (variant == 2) {w.own[0] = 0x30; w.own[5] = 0x77;}   /* a controller with an address of its own */
        CHECK(!qbt_boot(w.q, 3200000, mine));
        qbt_get_info(w.q, &info);
        CHECK(info.state == 2 && info.baud == 3200000 && w.resets == 1 && w.downloads > 3);
        if (variant == 2) CHECK(info.own_address && !w.wrote_address && !memcmp(info.address, w.own, 6));
        else CHECK(!info.own_address && w.wrote_address == 1 && !memcmp(info.address, mine, 6) && !memcmp(w.set_address, mine, 6));
        /* A command from the stack, through IBS wake, and its reply back. */
        qbt_set_service(w.q, true);
        const uint8_t reset[] = {1, 3, 0x0c, 0};
        CHECK(!qbt_transmit(w.q, reset, sizeof reset));
        for (unsigned i = 0; i < 400 && w.stack_n < 7; ++i) {pump(NULL); qbt_step(w.q); w.now += 1000000;}
        CHECK(w.stack_n == 7 && w.stack[0] == 4 && w.stack[4] == 3 && w.stack[5] == 0x0c && w.resets == 2);
        CHECK(!qbt_shutdown(w.q));
        finish();
    }
    start(Good);   /* no files, as on today's add-on */
    CHECK(qbt_boot(w.q, 3200000, mine) < 0 && !w.downloads);
    finish();
}
static void test_bad_controller(void) {
    for (unsigned mode = Silent; mode < Modes; ++mode) for (unsigned identify = 0; identify < 2; ++identify) {
        start(mode);
        give_files();
        const uint64_t from = w.now;
        const int e = identify ? qbt_identify(w.q) : qbt_boot(w.q, 3200000, mine);
        struct qbt_info info;
        qbt_get_info(w.q, &info);
        if (identify && (mode == DmaError || mode == Refuses)) CHECK(!e);
        else CHECK(e < 0 && (identify || info.state == 3));
        CHECK(w.now - from < 60000000000ull);   /* bounded, whatever the controller does */
        finish();
    }
}
static void test_random(void) {
    for (unsigned round = 0; round < 3000; ++round) {   /* H4 and HCI: noise, and frames with wrong lengths */
        start(Good);
        give_files();
        memcpy(w.own, placeholder, 6);
        if (round % 8 == 0) {CHECK(!qbt_boot(w.q, 3200000, mine)); qbt_set_service(w.q, true);}
        uint8_t b[600];
        for (unsigned i = 0; i < sizeof b; ++i) b[i] = (uint8_t)rnd();
        for (unsigned i = 0; i + 8 < sizeof b; i += 1 + rnd() % 60) if (rnd() & 1) {b[i] = 2 + rnd() % 4; b[i + 1] = rnd() & 1 ? 0x0e : 0x0f;}
        for (unsigned at = 0; at < sizeof b;) {
            unsigned n = 1 + rnd() % 64;
            if (n > sizeof b - at) n = sizeof b - at;
            CHECK(qbt_receive(w.q, b + at, n) <= n);
            qbt_step(w.q);
            at += n;
            w.now += rnd() % 5000000;
        }
        finish();
    }
    for (unsigned round = 0; round < 3000; ++round) {   /* files: cut short, or with bytes changed, in exact-size heap blocks */
        uint8_t *copy[3];
        size_t n[3] = {200, sizeof tlv, sizeof nvm};
        const uint8_t *from[3] = {elf, tlv, nvm};
        start(Good);
        w.elf_missing = round & 1;
        memcpy(w.own, placeholder, 6);
        for (unsigned i = 0; i < 3; ++i) {
            if (rnd() % 3 == 0) n[i] = rnd() % (n[i] + 1);
            copy[i] = malloc(n[i] ? n[i] : 1);
            memcpy(copy[i], from[i], n[i]);
            for (unsigned k = rnd() % 4; k && n[i]; --k) copy[i][rnd() % (rnd() & 1 ? n[i] : n[i] < 24 ? n[i] : 24)] = (uint8_t)rnd();
            w.file[i] = copy[i];
            w.file_n[i] = n[i];
        }
        (void)qbt_boot(w.q, 3200000, mine);
        finish();
        for (unsigned i = 0; i < 3; ++i) free(copy[i]);
    }
}
int main(void) {
    files();
    test_clock();
    test_policy();
    test_bringup();
    test_bad_controller();
    test_random();
    printf("amethyst bluetooth: %u checks passed\n", checks);
    return 0;
}
