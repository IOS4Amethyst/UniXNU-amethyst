// SPDX-License-Identifier: BSD-2-Clause-Patent
// GeniSpi.c's DMA transfer with and without the wire-time sleep, against a stand-in engine whose clock only moves in the waits.
#include "GeniSpi.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
static uint8_t txb[4096], rxb[4096];
static unsigned long long now, doneAt, slept, spun, sleeps;
static uint32_t len, fail;
static uint32_t rd(void *c, uint32_t r) {
    (void)c;
    const int done = doneAt && now >= doneAt;
    if (r == SE_DMA_TX_IRQ_STAT) return done ? GENI_DMA_DONE : 0;
    if (r == SE_DMA_RX_IRQ_STAT) return done ? (fail ? GENI_DMA_AHB_ERR : GENI_DMA_DONE) : 0;
    if (r == SE_GENI_M_IRQ_STATUS) return fail && done ? GENI_M_CMD_CANCEL_DONE : 0;
    return 0;
}
static void wr(void *c, uint32_t r, uint32_t v) {
    (void)c;
    if (r == SE_DMA_TX_LEN) {
        len = v;
        doneAt = now + (unsigned long long)v * 8 * 1000000 / 4800000 + 6;   // 4.8 MHz and a little overhead
        for (uint32_t i = 0; i < v; ++i) rxb[i] = (uint8_t)(txb[i] ^ i);
    }
}
static void delay(void *c, unsigned us) {(void)c; now += us; spun += us;}
static void nap(void *c, unsigned us) {(void)c; assert(doneAt); now += us; slept += us; ++sleeps;}
static void cache(void *c, void *p, size_t n) {(void)c; (void)p; (void)n;}
static int go(struct geni_spi *s, size_t n) {
    static uint8_t in[4096], out[4096];
    for (size_t i = 0; i < n; ++i) in[i] = (uint8_t)(i * 7);
    now = doneAt = slept = spun = sleeps = 0;
    const int rc = geni_spi_transfer(s, in, out, n, 0);
    if (!rc) for (size_t i = 0; i < n; ++i) assert(out[i] == (uint8_t)((uint8_t)(i * 7) ^ i));
    return rc;
}
int main(void) {
    struct geni_spi s = {0};
    s.se.rd = rd; s.se.wr = wr; s.se.delay_us = delay; s.poll_limit = 200000; s.use_dma = 1; s.cur_bpw = 8; s.cur_speed_hz = 4800000;
    s.dma.clean = s.dma.clean_inval = s.dma.inval = cache; s.dma.size = 4096;
    s.dma.tx_virt = txb; s.dma.rx_virt = rxb; s.dma.tx_phys = 0x10000; s.dma.rx_phys = 0x20000;
    assert(!go(&s, 1746)); assert(!sleeps && spun >= 2900);
    const unsigned long long before = spun;
    s.sleep_us = nap;
    for (size_t n = 1; n <= 4096; ++n) {
        assert(!go(&s, n));
        const unsigned long long wire = n * 8 * 1000000ull / 4800000;
        assert(sleeps == (wire >= GENI_SLEEP_MIN_US));
        assert(slept < wire || !sleeps);
        if (sleeps) assert(spun <= GENI_SLEEP_MARGIN_US + 8);
    }
    assert(!go(&s, 1746)); printf("1746 bytes: busy %llu us before, %llu us now, asleep %llu us\n", before, spun, slept);
    fail = 1; assert(go(&s, 1746) == GENI_ERR_IO && sleeps == 1); fail = 0;
    assert(!go(&s, 1746));
    puts("PASS");
    return 0;
}
