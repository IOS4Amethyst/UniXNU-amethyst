#!/usr/bin/env python3
"""Host test of package/AmethystL3Policy.h; also compares its speed pairs with volcano.dtsi when that is there."""
import re, subprocess, sys, tempfile
from pathlib import Path
ROOT = Path(__file__).resolve().parents[1]
C = r'''
#include <assert.h>
#include <stdio.h>
#include "AmethystL3Policy.h"
#define R(m) (1u << 30 | (m))
int main(void) {
    uint32_t t[40]; const uint32_t mhz[] = {0, 19, 29, 37, 42, 52, 57, 63, 71, 78, 79, 94};
    for (unsigned i = 0; i < 40; ++i) t[i] = i == 0 ? 0 : R(mhz[i < 12 ? i : 11]);
    struct AmethystL3 l;
    assert(amethyst_l3_table(&l, t) && l.count == 12 && l.khz[0] == 300000 && l.khz[11] == 1804800);
    assert(amethyst_l3_level(&l, 0) == 0 && amethyst_l3_level(&l, 364800) == 1 && amethyst_l3_level(&l, 364801) == 2);
    assert(amethyst_l3_level(&l, 9999999) == 11);
    // every Android pair is a level of the table and never rounds above it
    for (unsigned d = 0; d < 3; ++d) for (uint32_t k = 300000, last = 0; k < 3000000; k += 19200) {
        const uint32_t need = amethyst_l3_need(d, k); assert(need >= last && l.khz[amethyst_l3_level(&l, need)] >= need); last = need;
    }
    assert(!amethyst_l3_need(1, 0) && amethyst_l3_need(0, 441600) == 364800 && amethyst_l3_need(0, 441601) == 556800);
    assert(amethyst_l3_need(2, 5000000) == 1804800);
    // up at once, down after four windows, a single higher window starts the wait again
    assert(amethyst_l3_step(&l, 1804800) && l.at == 11 && !amethyst_l3_step(&l, 1804800));
    for (int i = 0; i < 3; ++i) assert(!amethyst_l3_step(&l, 0));
    assert(!amethyst_l3_step(&l, 1804800));
    for (int i = 0; i < 3; ++i) assert(!amethyst_l3_step(&l, 0));
    assert(amethyst_l3_step(&l, 0) && l.at == 0);
    // tables that must be refused: all zero, all ones, falling, one row
    uint32_t bad[40] = {0}; assert(!amethyst_l3_table(&l, bad) && !l.count);
    for (unsigned i = 0; i < 40; ++i) bad[i] = ~0u; assert(!amethyst_l3_table(&l, bad) && !l.count);
    for (unsigned i = 0; i < 40; ++i) bad[i] = R(90 - i); assert(!amethyst_l3_table(&l, bad) && !l.count);
    for (unsigned i = 0; i < 40; ++i) bad[i] = R(20 + i); assert(amethyst_l3_table(&l, bad) && l.count == 40);   // full table, no end mark
    puts("l3 policy: PASS");
}'''
dt = Path(sys.argv[1]) if len(sys.argv) > 1 else ROOT.parent / 'ufs-audit/volcano.dtsi'
if dt.is_file():
    text = dt.read_text(); at = text.index('qcom,target-dev = <&qcom_l3_dcvs_hw>'); header = (ROOT / 'package/AmethystL3Policy.h').read_text()
    for node, name in (('silver', 'Silver'), ('gold', 'Gold'), ('prime', 'Prime')):
        body = re.search(rf'\b{node} \{{.*?memfreq-tbl =(.*?);', text[at:], re.S)[1]
        want = re.findall(r'<\s*(\d+)\s+(\d+)\s*>', body)
        got = re.findall(r'\{(\d+), (\d+)\}', re.search(rf'kAmethystL3{name}\[\] = \{{(.*?)\}};', header, re.S)[1])
        assert want == got, (node, want, got)
    print('devicetree: speed pairs match')
with tempfile.TemporaryDirectory() as d:
    (Path(d) / 't.c').write_text(C)
    subprocess.run(['clang', '-Wall', '-Wextra', '-Werror', '-Wno-misleading-indentation', '-fsanitize=address,undefined', '-I', ROOT / 'package', f'{d}/t.c', '-o', f'{d}/t'], check=True)
    subprocess.run([f'{d}/t'], check=True)
