// cc -Wall -Werror -o /tmp/check-memory-audit scripts/check-memory-audit.c && /tmp/check-memory-audit
#include <assert.h>
#include <stdio.h>
#include "../package/touch/AmethystMemoryAudit.h"
static uint32_t ram[0x100];
static uint32_t rd(void *c, uint32_t o) {(void)c; assert(o < 0x400 && !(o & 3)); return ram[o / 4];}
int main(void) {
    struct amethyst_memory m = {0}; uint32_t sum = 0;
    amethyst_memory_speed(&m, 477, &sum); amethyst_memory_speed(&m, 0, &sum); amethyst_memory_speed(&m, 1828, &sum);
    assert(m.high == 2096 && m.low == 547 && m.reads == 2 && m.mean == 1321);
    ram[0x4c / 4] = 1; ram[0x6c / 4] = 2; ram[0x8c / 4] = 3;
    amethyst_memory_counts(&m, rd, 0); assert(m.aosd == 1 && m.cxsd == 2 && m.ddr == 3 && !m.modes);
    ram[0xb8 / 4] = AMETHYST_MEMORY_KEY; ram[0xbc / 4] = 3;
    ram[0xc0 / 4] = 0xd4; ram[0xc4 / 4] = 7; ram[0xd0 / 4] = 0x08340100; ram[0xd4 / 4] = 9; ram[0xe0 / 4] = 0x11; ram[0xe4 / 4] = 8;
    amethyst_memory_counts(&m, rd, 0); assert(m.modes == 3 && m.lpm[0] == 7 && m.lpm[1] == 8 && !m.lpm[2]);
    ram[0xbc / 4] = 21; amethyst_memory_counts(&m, rd, 0); assert(!m.modes);
    ram[0xbc / 4] = 20; amethyst_memory_counts(&m, rd, 0); assert(m.modes == 20);
    puts("PASS"); return 0;
}
