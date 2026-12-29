// SPDX-License-Identifier: BSD-2-Clause-Patent
// The memory's speed now, and how often the chip's deep sleep states were reached. Read only.
// Speed: the memory controller clock's period in ps at 0x240ba050 (volcano.dtsi mccc, clk-debug.c clk_debug_mux period_offset 0x50); the
// recovery's kernel reads 2096 MHz there with the memory voted to 2092 MHz. Counts: the power controller's statistics at 0xc3f0000
// (qcom_stats.c rpmh_v4_data): three 32-byte records from 0x48, count at +4: whole chip (aosd), CX rail (cxsd), memory (ddr); then the
// memory's own low power modes from 0xb8: key, number of modes, 16-byte modes with name, count, time.
#pragma once
#include <stdint.h>
#define AMETHYST_MEMORY_PERIOD 0x50u
#define AMETHYST_MEMORY_KEY 0xA1157A75u

struct amethyst_memory {
    uint32_t taken, screen_off, seconds;
    uint32_t low, mean, high, reads;          // MHz over the sampled second
    uint32_t aosd, cxsd, ddr;                 // times entered since power on
    uint32_t modes, lpm[4];                   // the memory's low power modes: times entered (modes 0: no valid key)
};
static inline uint32_t amethyst_memory_mhz(uint32_t period) {return period ? (uint32_t)(1000000u / period) : 0;}
static inline void amethyst_memory_speed(struct amethyst_memory *m, uint32_t period, uint32_t *sum) {
    const uint32_t mhz = amethyst_memory_mhz(period);
    if (!mhz) return;
    if (!m->reads || mhz < m->low) m->low = mhz;
    if (mhz > m->high) m->high = mhz;
    *sum += mhz;
    m->mean = *sum / ++m->reads;
}
static inline void amethyst_memory_counts(struct amethyst_memory *m, uint32_t (*read)(void *, uint32_t), void *context) {
    m->aosd = read(context, 0x4c);
    m->cxsd = read(context, 0x6c);
    m->ddr = read(context, 0x8c);
    m->modes = 0;
    if (read(context, 0xb8) != AMETHYST_MEMORY_KEY) return;
    const uint32_t modes = read(context, 0xbc);
    if (modes > 20) return;
    m->modes = modes;
    for (uint32_t i = 0, at = 0; i < modes && at < 4; ++i)
        if (!(read(context, 0xc0 + 16 * i) >> 8 & 0xff)) m->lpm[at++] = read(context, 0xc4 + 16 * i);
}
