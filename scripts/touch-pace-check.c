// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host check of goodix_diff_pace (scripts/test-touch-typing.py builds it): a key held 25-40 ms starts one press at both frame rates and
// ends as one press; two slow frames on the rim are noise; one deep frame never is a press.
#include <stdio.h>
#include "GoodixBerlinDiff.h"
enum { R = 18, C = 40, Base = 10640 };
static uint8_t grid[2 * R * C];
static struct GoodixDiffState s;
static int failures;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)
static void set(int r, int c, int v) { if (r >= 0 && r < R && c >= 0 && c < C) { grid[2 * (r * C + c)] = (uint8_t)v; grid[2 * (r * C + c) + 1] = (uint8_t)(v >> 8); } }
static void frame(unsigned us, int r, int c, int depth) {
    for (int i = 0; i < R; ++i) for (int k = 0; k < C; ++k) set(i, k, Base + (i * C + k) % 5);
    if (depth) for (int i = -1; i <= 1; ++i) for (int k = -1; k <= 1; ++k) set(r + i, c + k, Base - (i || k ? depth / 2 : depth));
    s.frameUs = us; goodix_diff_pace(&s); goodix_diff_frame(&s, grid);
}
static unsigned tap(unsigned us, int r, int c, unsigned frames) {
    goodix_diff_reset(&s, R, C); s.tune.rollover = 2;
    for (int i = 0; i < 40; ++i) frame(us, 0, 0, 0);
    for (unsigned i = 0; i < frames; ++i) frame(us, r, c, 1200);
    for (int i = 0; i < 20; ++i) frame(us, 0, 0, 0);
    CHECK(!s.pressed);
    return s.presses;
}
int main(void) {
    CHECK(tap(12500, 9, 20, 2) == 1); CHECK(tap(12500, 9, 20, 3) == 1); CHECK(tap(12500, 9, 20, 1) == 0);
    CHECK(tap(6250, 9, 20, 4) == 1); CHECK(tap(6250, 9, 20, 6) == 1); CHECK(tap(6250, 9, 20, 2) == 0);
    CHECK(tap(12500, 0, 30, 2) == 0); CHECK(tap(12500, 0, 30, 3) == 1);
    if (!failures) puts("PASS: Goodix pace: short keys at 80 and 160 frames a second, rim blips and single frames ignored");
    return failures != 0;
}
