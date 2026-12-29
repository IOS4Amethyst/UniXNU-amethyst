// cc -Wall -Werror -o /tmp/check-memory-rest scripts/check-memory-rest.c && /tmp/check-memory-rest [cmd-db dump]
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../package/touch/AmethystMemoryRest.h"
static void put(uint8_t *p, uint32_t v, unsigned n) {for (unsigned i = 0; i < n; ++i) p[i] = (uint8_t)(v >> (8 * i));}
int main(int argc, char **argv) {
    static uint8_t db[0x20000]; struct amethyst_bcm b;
    if (argc > 1) {
        FILE *f = fopen(argv[1], "rb"); assert(f); const size_t n = fread(db, 1, sizeof db, f); fclose(f);
        assert(!amethyst_bcm_find(db, n, "MC0", &b));
        printf("MC0 %x unit %u width %u low %x awake %x\n", b.address, b.unit, b.width, amethyst_memory_vote(&b, AMETHYST_MEMORY_LOW), amethyst_memory_vote(&b, AMETHYST_MEMORY_AWAKE));
        return 0;
    }
    put(db + 4, 0x0c0330db, 4); put(db + 8, 5, 2); put(db + 10, 0, 2); put(db + 12, 48, 2); put(db + 14, 2, 2);
    memcpy(db + 144, "ACV", 3); put(db + 160, 0x50000, 4); put(db + 164, 8, 2); put(db + 166, 0, 2);
    memcpy(db + 168, "MC0", 3); put(db + 184, 0x50010, 4); put(db + 188, 8, 2); put(db + 190, 8, 2);
    put(db + 192, 1, 4); put(db + 196, 1, 2);
    put(db + 200, 0x00650000, 4); put(db + 204, 4, 2);          // low half zero: the case the shared lookup stops at
    assert(!amethyst_bcm_find(db, sizeof db, "MC0", &b) && b.address == 0x50010 && b.unit == 0x00650000 && b.width == 4);
    assert(amethyst_bcm_find(db, sizeof db, "MC", &b) == -2 && amethyst_bcm_find(db, 100, "MC0", &b) == -1);
    put(db + 190, 0xffff, 2); assert(amethyst_bcm_find(db, 0x1000, "MC0", &b) == -3); put(db + 190, 8, 2);
    b = (struct amethyst_bcm){0x50010, 1000000, 4};
    assert(amethyst_memory_vote(&b, 547) == (0x60000000u | 2188u << 14 | 2188u) && amethyst_memory_vote(&b, 1708) == (0x60000000u | 6832u << 14 | 6832u));
    b.unit = 1000; assert(!amethyst_memory_vote(&b, 547));
    b.unit = 0xffffffff; b.width = 1; assert(!amethyst_memory_vote(&b, 547));
    puts("PASS"); return 0;
}
