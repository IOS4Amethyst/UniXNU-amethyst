// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host check of two contacts at once in package/touch/GoodixBerlinDiff.h (tune.rollover = 2), run by scripts/test-touch-typing.py.
// With a recording as argument (export.bin, "AMTFRM01"): replays it with rollover 1 and 2 and prints presses and pairs of both.
#include <stdio.h>
#include <stdlib.h>
#include "GoodixBerlinDiff.h"

static int failures;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)
enum { R = 18, C = 40, Base = 10640 };
static uint8_t grid[2 * R * C];
static struct GoodixDiffState s;
static void set(unsigned i, int16_t v) { grid[2 * i] = (uint8_t)v; grid[2 * i + 1] = (uint8_t)((uint16_t)v >> 8); }
static void fill(void) { for (unsigned i = 0; i < R * C; ++i) set(i, (int16_t)(Base + (int16_t)(i % 5))); }
static void blob(int r0, int c0, int depth) {
    for (int dr = -1; dr <= 1; ++dr)
        for (int dc = -1; dc <= 1; ++dc) {
            const unsigned i = (unsigned)(r0 + dr) * C + (unsigned)(c0 + dc);
            if (r0 + dr < 0 || r0 + dr >= R || c0 + dc < 0 || c0 + dc >= C) continue;
            int v = goodix_grid_value(grid, i) - Base, add = dr || dc ? depth / 2 : depth;
            set(i, (int16_t)(Base + (v < add ? v : add)));          // fingers do not add up: the deeper one wins
        }
}
static void one(int r, int c, unsigned n) { for (unsigned f = 0; f < n; ++f) { fill(); blob(r, c, -1300); goodix_diff_frame(&s, grid); } }
static void both(int r, int c, int r2, int c2, unsigned n) {
    for (unsigned f = 0; f < n; ++f) { fill(); blob(r, c, -1300); blob(r2, c2, -1250); goodix_diff_frame(&s, grid); }
}
static void idle(unsigned n) { fill(); for (unsigned f = 0; f < n; ++f) goodix_diff_frame(&s, grid); }
static void start(void) { goodix_diff_reset(&s, R, C); s.tune.rollover = 2; idle(GoodixDiffLearnFrames + 5); }
static int near(const struct GoodixDiffPress *p, int r, int c) { return abs(p->row16 - r * 16) <= 12 && abs(p->col16 - c * 16) <= 12; }

static int replay(const char *path) {
    FILE *f = fopen(path, "rb"); if (!f) return 2;
    struct { char magic[8]; uint32_t drv, sen, entry, count, newest, rate, zero; } h;
    if (fread(&h, 1, 36, f) != 36 || memcmp(h.magic, "AMTFRM01", 8) || h.drv * h.sen > GoodixDiffMaxNodes) return 2;
    uint8_t *all = malloc((size_t)h.entry * h.count); const size_t n = fread(all, h.entry, h.count, f); fclose(f);
    for (unsigned mode = 1; mode <= 2; ++mode) {
        goodix_diff_reset(&s, h.drv, h.sen); s.tune.rollover = mode; unsigned was = 0;
        for (size_t k = 0; k < n; ++k) {
            goodix_diff_frame(&s, all + k * h.entry + 8);
            if (s.pairs != was) { was = s.pairs; printf("  pair at frame %zu: %u,%u:%d with %u,%u:%d\n", k, s.live.row16, s.live.col16,
                s.live.value, s.two.live.row16, s.two.live.col16, s.two.live.value); }
        }
        printf("%s rollover=%u frames=%zu presses=%u active=%u shorts=%u rollovers=%u pairs=%u noisy=%u\n", path, mode, n, s.presses, s.active,
               s.shorts, s.rollovers, s.pairs, s.noisy);
    }
    free(all); return 0;
}

int main(int argc, char **argv) {
    if (argc > 1) return replay(argv[1]);
    // Pinch open: two fingers 4 rows apart at first, then apart along both axes; both follow, with their own serials.
    start(); both(8, 18, 8, 23, 3); CHECK(s.pressed && !s.two.down);
    both(8, 18, 8, 23, 3); CHECK(s.two.down && s.pairs == 1 && s.serial == 1 && s.two.serial == 2 && s.presses == 2);
    int a = 18, b = 23;
    for (unsigned f = 0; f < 14; ++f) { a -= 1; b += 1; both(8, a, 8, b, 1); CHECK(s.pressed && s.two.down && s.presses == 2); }
    CHECK((near(&s.report, 8, a) && near(&s.two.report, 8, b)) || (near(&s.report, 8, b) && near(&s.two.report, 8, a)));
    CHECK(s.moving && s.two.moving);
    // Both held still for a while: neither fades into the baseline.
    both(8, a, 8, b, 300); CHECK(s.pressed && s.two.down && s.presses == 2);
    // Pinch closed again to 3 nodes: still two; never swapped.
    const int firstLow = s.report.col16 < s.two.report.col16;
    for (; b - a > 4; ++a, --b) { both(8, a, 8, b, 1); CHECK(s.two.down && (s.report.col16 < s.two.report.col16) == firstLow); }
    CHECK(s.presses == 2);
    // The first contact lifts: the second carries on where it is with the same serial; then it lifts too.
    if (firstLow) one(8, b, 6); else one(8, a, 6);
    CHECK(s.pressed && !s.two.down && s.serial == 2 && s.promotions == 1 && near(&s.report, 8, firstLow ? b : a) && s.presses == 2);
    idle(6); CHECK(!s.pressed && s.presses == 2);
    // A finger alone afterwards is one new press.
    one(4, 10, 5); CHECK(s.pressed && s.serial == 3 && !s.two.down); idle(6); CHECK(!s.pressed);

    // The second lifts while the first stays, and joins again.
    start(); one(5, 10, 4); both(5, 10, 12, 30, 5); CHECK(s.two.down);
    one(5, 10, 5); CHECK(s.pressed && !s.two.down && s.serial == 1 && near(&s.report, 5, 10));
    both(5, 10, 12, 30, 5); CHECK(s.two.down && s.two.serial == 3 && s.serial == 1);
    idle(6); CHECK(!s.pressed && !s.two.down);

    // A second finger joins a moving first one; both then move the same way (two-finger drag), fast enough to pass the other's old spot.
    start(); for (int c = 8; c < 14; ++c) one(9, c, 1);
    CHECK(s.pressed && s.moving);
    both(9, 14, 5, 14, 4); CHECK(s.two.down);
    for (int c = 14; c < 30; c += 2) both(9, c, 5, c, 1);
    CHECK(s.two.down && s.presses == 2 && near(&s.report, 9, 28) && near(&s.two.report, 5, 28)); idle(6);

    // Fingers in one line, 4 apart, moving 3 nodes a frame along it: neither is lost.
    start(); both(9, 8, 9, 12, 8); CHECK(s.two.down);
    for (int c = 11; c < 30; c += 3) both(9, c, 9, c + 4, 1);
    CHECK(s.pressed && s.two.down && s.presses == 2); idle(6); CHECK(!s.pressed && !s.two.down);

    // Slid together into one blob: one contact ends, one stays, no third press.
    start(); both(8, 10, 8, 16, 7); CHECK(s.two.down); both(8, 11, 8, 15, 1); both(8, 12, 8, 14, 1); one(8, 13, 6);
    CHECK(s.pressed && !s.two.down && s.presses == 2); idle(6); CHECK(!s.pressed);

    // Two fingers close together on one sensor line for a while, then gone: nothing stays behind (the gap was learned as a dip).
    for (int gap = 3; gap <= 9; ++gap) {
        start(); both(8, 10, 8, 10 + gap, 60); idle(4); CHECK(!s.pressed && !s.two.down);
        for (unsigned i = 0; i < R * C; ++i) CHECK(s.d[i] > -GoodixDiffRelease);
        const unsigned before = s.presses; idle(60); CHECK(!s.pressed && s.presses == before);
    }

    // Typing with two thumbs: each key is its own press; the first one's lift does not touch the second.
    start(); one(4, 30, 4); both(4, 30, 13, 30, 4); one(13, 30, 4);
    CHECK(s.pressed && s.serial == 2 && s.presses == 2 && !s.moving); idle(4); CHECK(!s.pressed && s.presses == 2);

    // One wide, flat thumb is one contact, held and swiped.
    start();
    for (unsigned f = 0; f < 20; ++f) {
        fill(); for (int r = 5; r <= 9; ++r) { blob(r, 20 + (int)f / 2, -1300); }
        goodix_diff_frame(&s, grid);
    }
    CHECK(s.pressed && s.pairs == 0 && s.presses == 1); idle(6);
    // One finger alone, every spot of a swipe, also with a weak dip far away: never a pair.
    start(); for (int c = 36; c >= 4; --c) { fill(); blob(9, c, -1300); blob(3, 37, -480); goodix_diff_frame(&s, grid); }
    CHECK(s.pressed && s.pairs == 0 && s.presses == 1); idle(6);
    // Held past the stuck limit: both end together.
    start(); both(5, 10, 12, 30, GoodixDiffStuckFrames + 5); CHECK(s.stuck == 1 && s.presses >= 2);

    if (failures) return 1;
    puts("PASS: Goodix pinch: two contacts open, close, hold, drag together, join and leave in any order, keep their serials; wide thumb, "
         "swipe and weak dips stay one contact");
    return 0;
}
