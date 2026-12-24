/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "AmethystBtUart.h"
#ifdef KERNEL
#include <sys/errno.h>
#else
#include <errno.h>
#endif
static uint32_t rd(const struct amethyst_bt_gcc *g, uint32_t r) {return g->read(g->context, r);}
static void wr(const struct amethyst_bt_gcc *g, uint32_t r, uint32_t v) {g->write(g->context, r, v);}

bool amethyst_bt_uart_clocked(const struct amethyst_bt_gcc *g)
{
    return (rd(g, AMETHYST_GCC_VOTE) & AMETHYST_BT_VOTE_BITS) == AMETHYST_BT_VOTE_BITS && !(rd(g, AMETHYST_GCC_S4_CBCR) >> 31);
}
int amethyst_bt_uart_clock(const struct amethyst_bt_gcc *g, bool on)
{
    uint32_t v = rd(g, AMETHYST_GCC_VOTE);
    if (!on) {
        if (v & 1u << 8) wr(g, AMETHYST_GCC_VOTE, v & ~(1u << 8));
        return 0;
    }
    const uint32_t pll = rd(g, AMETHYST_GCC_GPLL0_VOTE);
    if (!(pll & 1)) wr(g, AMETHYST_GCC_GPLL0_VOTE, pll | 1);
    unsigned i = 0;
    for (; i < 1000 && !(rd(g, 0) >> 31); ++i) g->delay_us(g->context, 1);
    if (i == 1000) return -ETIMEDOUT;
    if ((v & AMETHYST_BT_VOTE_BITS) != AMETHYST_BT_VOTE_BITS) wr(g, AMETHYST_GCC_VOTE, v | AMETHYST_BT_VOTE_BITS);
    for (i = 0; i < 1000 && !amethyst_bt_uart_clocked(g); ++i) g->delay_us(g->context, 1);
    return i == 1000 ? -ETIMEDOUT : 0;
}
int amethyst_bt_uart_source(const struct amethyst_bt_gcc *g, uint32_t baud, uint32_t *hz)
{
    uint32_t m, n, rate;
    switch (baud) {
        case 115200: m = 384; n = 15625; rate = 7372800; break;
        case 3200000: m = 64; n = 375; rate = 51200000; break;
        default: return -EINVAL;
    }
    const uint32_t root = AMETHYST_GCC_S4_RCG;
    /* The SE is Bluetooth's alone. Hardware frequency switching off (DFSR bit 0), then M, N, D and the source, then the update bit. */
    wr(g, root + 0x14, rd(g, root + 0x14) & ~1u);
    if (rd(g, root + 0x14) & 1) return -EIO;
    wr(g, root + 8, (rd(g, root + 8) & ~0xffffu) | m);
    wr(g, root + 12, (rd(g, root + 12) & ~0xffffu) | (~(n - m) & 0xffffu));
    wr(g, root + 16, (rd(g, root + 16) & ~0xffffu) | (~n & 0xffffu));
    /* Divider 1, source 6 (GPLL0 even, 300 MHz), dual-edge M/N. */
    wr(g, root + 4, (rd(g, root + 4) & ~(0x1fu | 0x700u | 0x3000u | 0x100000u)) | 1u | 6u << 8 | 2u << 12);
    wr(g, root, rd(g, root) | 1u);
    for (unsigned i = 0; i < 1000; ++i) {
        if (!(rd(g, root) & 1)) {*hz = rate; return 0;}
        g->delay_us(g->context, 1);
    }
    return -ETIMEDOUT;
}
