// SPDX-License-Identifier: BSD-2-Clause-Patent
// The memory at its lowest speed while the screen is off. The boot loader's vote keeps it at 1709 MHz (kaud138, [memory2]); with
// /chosen amethyst-memory-off=1 our vote for the memory resource (MC0) becomes the lowest level when the panel sleeps and 1708 MHz's again
// before it wakes. A vote is a minimum: the GPU, the DSPs and the display have their own and the highest one counts.
// Vote: bcm-voter.c and icc-rpmh.c with volcano.c's ebi node (4 bytes wide): kB/s = MHz * 4000 (the recovery's kernel asks for 8368000 at
// 2092 MHz), then kB/s * 1000 * aux width / 4 / aux unit, 14 bits. cmd-db aux: u32 unit, u16 width, u8 clock domain, u8 reserved.
// Host test: scripts/check-memory-rest.c.
#pragma once
#include <stddef.h>
#include <stdint.h>
#define AMETHYST_MEMORY_LOW 547u
#define AMETHYST_MEMORY_AWAKE 1708u

struct amethyst_bcm {uint32_t address, unit, width;};
static inline uint32_t amethyst_le(const uint8_t *p, unsigned bytes) {
    uint32_t v = 0;
    for (unsigned i = 0; i < bytes; ++i) v |= (uint32_t)p[i] << (8 * i);
    return v;
}
// Header as in QcomRpmh.c's qcom_cmd_db_find, whose list of 16-bit levels ends at a zero and so cannot carry this aux data.
static inline int amethyst_bcm_find(const uint8_t *db, size_t bytes, const char *name, struct amethyst_bcm *out) {
    uint8_t id[8] = {0};
    if (bytes < 144 || amethyst_le(db + 4, 4) != 0x0c0330dbu) return -1;
    for (unsigned i = 0; i < 8 && name[i]; ++i) id[i] = (uint8_t)name[i];
    for (unsigned s = 0; s < 8; ++s) {
        const uint8_t *slave = db + 8 + 16 * s;
        if (!amethyst_le(slave, 2)) break;
        const size_t heads = 144u + amethyst_le(slave + 2, 2), data = 144u + amethyst_le(slave + 4, 2), count = amethyst_le(slave + 6, 2);
        if (heads > bytes || count * 24 > bytes - heads) return -3;
        for (size_t e = 0; e < count; ++e) {
            const uint8_t *entry = db + heads + 24 * e;
            unsigned same = 1;
            for (unsigned i = 0; i < 8; ++i) if (entry[i] != id[i]) same = 0;
            if (!same) continue;
            const size_t length = amethyst_le(entry + 20, 2), at = data + amethyst_le(entry + 22, 2);
            if (length < 8 || at > bytes || length > bytes - at) return -3;
            out->address = amethyst_le(entry + 16, 4);
            out->unit = amethyst_le(db + at, 4);
            out->width = amethyst_le(db + at + 4, 2);
            return out->address && out->unit && out->width ? 0 : -3;
        }
    }
    return -2;
}
// The command's data for a speed, average and peak alike; 0 if it does not fit.
static inline uint32_t amethyst_memory_vote(const struct amethyst_bcm *b, uint32_t mhz) {
    const uint64_t v = (uint64_t)mhz * 4000u * 1000u * b->width / 4u / b->unit;
    if (!v || v > 0x3fff) return 0;
    return 1u << 30 | 1u << 29 | (uint32_t)v << 14 | (uint32_t)v;
}
