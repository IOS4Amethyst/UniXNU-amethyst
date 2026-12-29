// cc -Wall -Werror -o /tmp/check-display-audit scripts/check-display-audit.c && /tmp/check-display-audit
#include <assert.h>
#include <stdio.h>
#include "../package/touch/AmethystDisplayAudit.h"
static uint32_t gdsc, ahb, reads[3];
static uint32_t rd(void *c, uint32_t block, uint32_t offset) {
    (void)c; ++reads[block]; assert(!(offset & 3));
    if (block) return 0x100 * block + offset;
    assert(offset < 0x11008);
    if (offset == 0x9000) return gdsc;
    if (offset == 0x804c) return ahb;
    if (offset == 0x8008) return 1;                 // on and enabled
    return 0x80000000u;                             // stopped
}
static uint32_t clk[0x4000], stuck; static unsigned writes, waited; static uint32_t order[64];
static uint32_t crd(void *c, uint32_t o) {(void)c; return clk[o / 4];}
static void cwr(void *c, uint32_t o, uint32_t v) {(void)c; order[writes++] = o; if (o != stuck) clk[o / 4] = (v & 1u) | (v & 1u ? 0 : 0x80000000u); else clk[o / 4] = v & 1u;}
static void cwait(void *c, uint32_t us) {(void)c; waited += us;}
static void gate(void) {
    const struct amethyst_gate g = {0, crd, cwr, cwait};
    for (int i = 0; i < 10; ++i) clk[amethyst_gate_clock[i] / 4] = 1;
    clk[0x802c / 4] = 0x80000000u;                                   // escape was off: stays off
    clk[0x804c / 4] = clk[0xa020 / 4] = clk[0xc004 / 4] = clk[0xe050 / 4] = 1;
    uint32_t mask = amethyst_gate_off(&g);
    assert(mask == (0x3ffu & ~(1u << 3)) && writes == 9 && order[0] == 0x8004 && order[8] == 0x8008);
    assert(clk[0x804c / 4] == 1 && clk[0xa020 / 4] == 1 && clk[0xc004 / 4] == 1 && clk[0xe050 / 4] == 1);
    writes = 0; assert(!amethyst_gate_on(&g, mask) && writes == 9 && order[0] == 0x8008 && order[8] == 0x8004 && clk[0x802c / 4] == 0x80000000u);
    stuck = 0x8020; writes = 0;                                      // vsync refuses to stop: everything runs again
    assert(!amethyst_gate_off(&g) && waited >= 5000);
    for (int i = 0; i < 10; ++i) if (i != 3) assert(clk[amethyst_gate_clock[i] / 4] == 1);
}
int main(void) {
    gate();
    struct amethyst_audit a = {0};
    gdsc = 0x80000000u; ahb = 1; amethyst_audit_take(&a, rd, 0);
    assert(a.taken == 2 && a.running == (1u << 0 | 1u << 10) && a.enabled == a.running && a.dsi_ctrl == 0x204 && a.frames == 0x1ac);
    reads[1] = reads[2] = 0;
    gdsc = 0; amethyst_audit_take(&a, rd, 0); assert(a.taken == 1 && !reads[1] && !reads[2] && !a.frames);
    gdsc = 0x80000000u; ahb = 0x80000000u; reads[1] = reads[2] = 0; amethyst_audit_take(&a, rd, 0); assert(a.taken == 1 && !reads[1] && !reads[2]);
    puts("PASS"); return 0;
}
