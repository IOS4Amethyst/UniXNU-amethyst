#!/usr/bin/env python3
"""Host test of package/TorchCore.h against a model of the flash block."""
import subprocess, tempfile
from pathlib import Path
ROOT = Path(__file__).resolve().parents[1]
C = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "TorchCore.h"
static uint8_t r[256]; static int fail, n, lit; static uint8_t led;
static int rd(void *c, uint8_t a, uint8_t *v) {(void)c; if (++n == fail) return 2; *v = r[a]; return 0;}
static int wr(void *c, uint8_t a, uint8_t v) {
    (void)c; if (++n == fail) return 2; r[a] = v;
    if (a == TORCH_CHANNELS && v) {   // lit: everything else must be set by now
        lit = 1; assert(v == 1 << led && r[TORCH_MODULE] == 0x80 && (r[TORCH_STEP] >> led & 1) && !(r[TORCH_STROBE + led] & 0x74) && (r[TORCH_TARGET + led] & 0x7f) <= 19);
    }
    return 0;
}
static void reset(void) {memset(r, 0, sizeof r); r[4] = 0x18; r[5] = 7; r[TORCH_STROBE + led] = 0x77; r[TORCH_TARGET + led] = 0xff; r[TORCH_STEP] = 0xf0; fail = n = lit = 0;}
int main(void) {
    const struct TorchBus b = {0, rd, wr};
    for (led = 0; led < 4; ++led) {
    reset(); assert(!torch_on(&b, led, 50, 1) && lit && (r[TORCH_TARGET + led] & 0x7f) == 9 && r[TORCH_TIMER + led] == 0xff && r[TORCH_STROBE + led] == 3 && r[TORCH_STEP] == (0xf0 | 1 << led));
    assert(!torch_off(&b, led) && !r[TORCH_CHANNELS] && !r[TORCH_MODULE] && !r[TORCH_TARGET + led]);
    reset(); assert(!torch_on(&b, led, 5, 0) && (r[TORCH_TARGET + led] & 0x7f) == 0 && !r[TORCH_TIMER + led]);
    reset(); assert(!torch_on(&b, led, 100000, 1) && (r[TORCH_TARGET + led] & 0x7f) == 19);       // never above 100 mA
    reset(); assert(!torch_on(&b, led, 0, 1) && !lit);
    reset(); r[5] = 4; assert(torch_on(&b, led, 50, 1) == -19 && !lit && n == 2);            // another chip: read only
    reset(); r[TORCH_STATUS2] = 0x40; assert(torch_on(&b, led, 50, 1) == -5 && !lit);
    reset(); r[TORCH_STATUS2] = 0x01; assert(torch_on(&b, led, 50, 1) == -5 && !lit);
    reset(); assert(!torch_on(&b, led, 50, 1)); const int all = n;
    for (int i = 1; i <= all; ++i) {reset(); fail = i; assert(torch_on(&b, led, 50, 1) && !r[TORCH_CHANNELS] && !r[TORCH_MODULE]);}   // any lost command: dark
    for (int i = 1; i <= 3; ++i) {reset(); assert(!torch_on(&b, led, 50, 1)); n = 0; fail = i; assert(torch_off(&b, led) && (!r[TORCH_CHANNELS] || !r[TORCH_MODULE]));}
    }
    reset(); led = 0; assert(torch_on(&b, 4, 50, 1) == -22 && !n);
    puts("torch: PASS");
}'''
with tempfile.TemporaryDirectory() as d:
    (Path(d) / 't.c').write_text(C)
    subprocess.run(['clang', '-Wall', '-Wextra', '-Werror', '-Wno-misleading-indentation', '-fsanitize=address,undefined', '-I', ROOT / 'package', f'{d}/t.c', '-o', f'{d}/t'], check=True)
    subprocess.run([f'{d}/t'], check=True)
