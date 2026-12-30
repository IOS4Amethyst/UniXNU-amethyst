// SPDX-License-Identifier: BSD-2-Clause-Patent
// Which speed the CPUs' shared L3 cache gets, from the CPU clusters' own speeds. Plain functions, tested on the PC by
// scripts/test-amethyst-l3.py. The hardware is the EPSS L3 of milos.dtsi (qcom,milos-epss-l3 at 0x17d90000): enable 0x0, state 0x20,
// vote 0x90, table 0x100 with the CPU domains' row format. The speed pairs are volcano.dtsi's memlat tables (qcom,cpufreq-memfreq-tbl).
#pragma once
#include <stdint.h>
struct AmethystL3Pair {uint32_t cpuKHz, l3KHz;};
static const struct AmethystL3Pair kAmethystL3Silver[] = {{441600, 364800}, {595200, 556800}, {787200, 710400}, {902400, 806400},
    {1113600, 998400}, {1228800, 1094400}, {1344000, 1209600}, {1497600, 1363200}, {1708800, 1497600}, {1804800, 1516800}, {2054400, 1804800}};
static const struct AmethystL3Pair kAmethystL3Gold[] = {{480000, 364800}, {940800, 556800}, {1190400, 710400}, {1286400, 902400},
    {1497600, 1209600}, {1708800, 1363200}, {2073600, 1497600}, {2400000, 1516800}, {2707200, 1804800}};
static const struct AmethystL3Pair kAmethystL3Prime[] = {{480000, 364800}, {633600, 556800}, {960000, 806400}, {1324800, 998400},
    {1651200, 1209600}, {1766400, 1363200}, {2208000, 1497600}, {2496000, 1516800}, {2918400, 1804800}};

// The first pair at or above the CPU's speed; the last one above the table.
static inline uint32_t amethyst_l3_need(unsigned domain, uint32_t cpuKHz) {
    const struct AmethystL3Pair *t = domain == 0 ? kAmethystL3Silver : domain == 1 ? kAmethystL3Gold : kAmethystL3Prime;
    const unsigned n = domain == 0 ? sizeof kAmethystL3Silver / sizeof *t : domain == 1 ? sizeof kAmethystL3Gold / sizeof *t
                                                                                      : sizeof kAmethystL3Prime / sizeof *t;
    if (!cpuKHz) return 0;
    for (unsigned i = 0; i < n; ++i) if (t[i].cpuKHz >= cpuKHz) return t[i].l3KHz;
    return t[n - 1].l3KHz;
}

#define AMETHYST_L3_ROWS 40u
struct AmethystL3 {uint32_t count, khz[AMETHYST_L3_ROWS]; uint32_t at, down;};

// The table ends at two equal speeds. Returns 0, and no vote may be made, unless it rises throughout and its speeds are believable.
static inline int amethyst_l3_table(struct AmethystL3 *l, const uint32_t *rows) {
    l->count = l->at = l->down = 0;
    uint32_t n = 0;
    for (; n < AMETHYST_L3_ROWS; ++n) {
        const uint32_t khz = (rows[n] >> 30) ? 19200u * (rows[n] & 0xff) : 300000u;
        if (n && khz == l->khz[n - 1]) break;
        if (khz < 100000u || khz > 2500000u || (n && khz < l->khz[n - 1])) return 0;
        l->khz[n] = khz;
    }
    if (n < 2) return 0;
    l->count = n;
    return 1;
}
static inline uint32_t amethyst_l3_level(const struct AmethystL3 *l, uint32_t needKHz) {
    uint32_t i = 0;
    while (i + 1 < l->count && l->khz[i] < needKHz) ++i;
    return i;
}
// One governor window. Up at once, down after 4 windows that asked for less. Returns 1 when `at` changed and must be written.
static inline int amethyst_l3_step(struct AmethystL3 *l, uint32_t needKHz) {
    const uint32_t want = amethyst_l3_level(l, needKHz);
    if (want == l->at) {l->down = 0; return 0;}
    if (want < l->at && ++l->down < 4) return 0;
    l->at = want; l->down = 0;
    return 1;
}
