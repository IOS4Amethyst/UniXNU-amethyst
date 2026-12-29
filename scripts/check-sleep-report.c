// cc -Wall -Werror -fsanitize=address,undefined -o /tmp/check-sleep-report scripts/check-sleep-report.c && /tmp/check-sleep-report
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../package/touch/AmethystSleepReport.h"
static uint32_t ram[0x1000];
static uint32_t limit;
static uint32_t rd(void *c, uint32_t o) {(void)c; assert(o < limit && !(o & 3)); return ram[o / 4];}
int main(void) {
    struct amethyst_sleep_report r = {0};
    limit = AMETHYST_SLEEP_REPORT_BYTES;
    amethyst_sleep_report_take(&r, rd, 0); assert(!r.lines);
    // The recovery's report: 31 lines of room, two written, only voter 24 (memory helper) blocks with 5.
    ram[0] = 0xcc | 31 << 8; ram[1] = 1000 | 5u << 24;
    ram[2] = 0xabf61d50; ram[2 + 7] = 5; ram[10] = 0xb1aefe2e; ram[10 + 7] = 5;
    amethyst_sleep_report_take(&r, rd, 0);
    assert(r.lines == 2 && r.clear == 0 && r.blocked[24] == 2 && r.most[24] == 5);
    for (unsigned v = 0; v < 24; ++v) assert(!r.blocked[v]);
    ram[18] = 1; ram[26] = 2; ram[27] = 0x00030000;      // a clear line, then voter 2
    amethyst_sleep_report_take(&r, rd, 0); assert(r.lines == 4 && r.clear == 1 && r.blocked[2] == 1 && r.most[2] == 3);
    ram[0] = 0xcc | 255 << 8; for (unsigned i = 2; i < 256; ++i) ram[i] = ~0u;       // more lines than fit: stays inside
    amethyst_sleep_report_take(&r, rd, 0); assert(r.lines == 31 && r.blocked[25] == 31 && r.most[25] == 255);
    ram[0] = 0xaa; amethyst_sleep_report_take(&r, rd, 0); assert(!r.lines && !r.blocked[25]);

    struct amethyst_disp_votes d = {0};
    memset(ram, 0, sizeof ram); limit = 0;
    amethyst_disp_votes_take(&d, 1u << 31 | 1, rd, 0, 672, 24, 0x2c, 0x38, 0x3c); assert(!d.count);      // clock off: nothing is read
    amethyst_disp_votes_take(&d, 0, rd, 0, 672, 24, 0x2c, 0x38, 0x3c); assert(!d.count);
    limit = AMETHYST_DISP_RSC_BYTES;
    const uint32_t two = 0x1c00 + 2 * 672;
    ram[(two + 0x2c) / 4] = 5; ram[(two + 0x38) / 4] = 0x50000; ram[(two + 0x3c) / 4] = 0x60001234; ram[(two + 0x38 + 48) / 4] = 0x50004; ram[(two + 0x3c + 48) / 4] = 7;
    amethyst_disp_votes_take(&d, 1, rd, 0, 672, 24, 0x2c, 0x38, 0x3c);
    assert(d.count == 2 && d.slots == 4 && d.address[0] == 0x20050000 && d.data[0] == 0x60001234 && d.address[1] == 0x20050004 && d.data[1] == 7);
    for (unsigned s = 0; s < 4; ++s) ram[(0x1c00 + s * 672 + 0x2c) / 4] = ~0u;
    amethyst_disp_votes_take(&d, 1, rd, 0, 672, 24, 0x2c, 0x38, 0x3c); assert(d.count == AMETHYST_DISP_VOTES);
    puts("PASS"); return 0;
}
