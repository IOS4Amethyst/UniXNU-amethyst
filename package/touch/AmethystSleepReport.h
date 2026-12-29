// SPDX-License-Identifier: BSD-2-Clause-Patent
// Who keeps the whole chip awake: the power controller's own report, and the display's leftover votes. Both read only.
// Report: asked for with a message to the power controller ({class: lpm_mon, type: cxpc, ...}), which then writes a table at 0xc320000
// (volcano.dtsi sys-pm-vx; layout from the vendor kernel's sys_pm_vx.c): word 0 = type 0xcc and number of lines (bits 8-15), word 1 =
// period in ms and flags, then per line a time stamp and one byte per voter, 26 voters padded to 28 bytes; 0 = did not block.
// Tried under the recovery's kernel on this phone: 31 lines of room, one line written every 5 s.
// Votes: the display has a vote channel of its own at 0xaf20000 (volcano.dtsi disp_rsc, command slots from 0x1c00). iOS never uses it,
// so what the boot loader asked for there stays. Readable only while DISP_CC's RSCC AHB clock (0xc00c) runs.
#pragma once
#include <stdint.h>
#include <stddef.h>
#define AMETHYST_SLEEP_REPORT 0x0c320000ull
#define AMETHYST_SLEEP_REPORT_BYTES 0x400u
#define AMETHYST_SLEEP_VOTERS 26u
#define AMETHYST_SLEEP_ASK "{class: lpm_mon, type: cxpc, dur: 1000, flush: 5, ts_adj: 1}"
#define AMETHYST_SLEEP_STOP "{class: lpm_mon, type: cxpc, dur: 1000, flush: 1, log_once: 1}"
#define AMETHYST_DISP_RSC 0x0af20000ull
#define AMETHYST_DISP_RSC_BYTES 0x4000u
#define AMETHYST_DISP_RSC_SLOTS 0x1c00u
#define AMETHYST_DISP_RSC_CLOCK 0xc00cu
#define AMETHYST_DISP_VOTES 18u

struct amethyst_sleep_report {
    uint32_t taken, screen_off, seconds;
    uint32_t head, lines, clear;              // lines: with a time stamp; clear: lines on which nobody blocked
    uint8_t blocked[AMETHYST_SLEEP_VOTERS];   // lines on which this voter blocked
    uint8_t most[AMETHYST_SLEEP_VOTERS];      // its highest value
};
struct amethyst_disp_votes {uint32_t taken, clock, id, slots, count, address[AMETHYST_DISP_VOTES], data[AMETHYST_DISP_VOTES];};
typedef uint32_t (*amethyst_word_read)(void *context, uint32_t offset);

static inline void amethyst_sleep_report_take(struct amethyst_sleep_report *r, amethyst_word_read read, void *context) {
    r->head = read(context, 0);
    r->lines = r->clear = 0;
    for (uint32_t v = 0; v < AMETHYST_SLEEP_VOTERS; ++v) r->blocked[v] = r->most[v] = 0;
    if ((r->head & 0xff) != 0xcc) return;
    uint32_t room = r->head >> 8 & 0xff;
    const uint32_t line = 4 + (AMETHYST_SLEEP_VOTERS + 3) / 4 * 4;
    if (room > (AMETHYST_SLEEP_REPORT_BYTES - 8) / line) room = (AMETHYST_SLEEP_REPORT_BYTES - 8) / line;
    for (uint32_t l = 0; l < room; ++l) {
        const uint32_t at = 8 + l * line;
        if (!read(context, at)) break;
        ++r->lines;
        uint32_t any = 0;
        for (uint32_t v = 0; v < AMETHYST_SLEEP_VOTERS; ++v) {
            const uint8_t value = (uint8_t)(read(context, at + 4 + (v & ~3u)) >> 8 * (v & 3));
            if (!value) continue;
            any = 1;
            ++r->blocked[v];
            if (value > r->most[v]) r->most[v] = value;
        }
        if (!any) ++r->clear;
    }
}
// Every enabled command of the first slots: its resource address and the value last asked for.
static inline void amethyst_disp_votes_take(struct amethyst_disp_votes *d, uint32_t clock, amethyst_word_read read, void *context,
                                            uint32_t slot_stride, uint32_t cmd_stride, uint32_t enable, uint32_t address, uint32_t data) {
    d->clock = clock;
    d->count = d->slots = d->id = 0;
    if (clock >> 31 || !(clock & 1)) return;
    d->id = read(context, 0);
    for (uint32_t s = 0; s < 4; ++s) {
        const uint32_t base = AMETHYST_DISP_RSC_SLOTS + s * slot_stride, on = read(context, base + enable) & 0xffff;
        if (on) d->slots |= 1u << s;
        for (uint32_t c = 0; c < 16 && d->count < AMETHYST_DISP_VOTES; ++c) {
            if (!(on >> c & 1)) continue;
            d->address[d->count] = read(context, base + address + c * cmd_stride) | s << 28;     // the slot in the top digit
            d->data[d->count++] = read(context, base + data + c * cmd_stride);
        }
    }
}
