// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host check of the typing behaviour of package/touch/GoodixBerlinDiff.h (build with -I package/touch; scripts/test-goodix-typing.py
// does that). Finger shapes as in scripts/log/check-goodix-diff.c: a 3x3 blob, centre about -1300, ring at half depth.
//  - a tap ends after tune.tapRelease weak frames, a swipe after tune.release;
//  - rollover: a second finger on a tap, far enough away and a separate blob, ends the tap and becomes its own press after
//    tune.hold frames; the first finger, still down, is not pressed again until it lifts and comes back;
//  - no rollover for one wide thumb, a finger close by, a swipe, or with tune.rollover = 0;
//  - a second finger already seen when the tap lifts keeps those frames toward its hold.
#include <stdio.h>
#include "GoodixBerlinDiff.h"

static int failures;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

enum { R = 18, C = 40, Base = 10640 };
static uint8_t grid[2 * R * C];
static struct GoodixDiffState s;
static void set(unsigned i, int16_t v) { grid[2 * i] = (uint8_t)v; grid[2 * i + 1] = (uint8_t)((uint16_t)v >> 8); }
static void fill(void) { for (unsigned i = 0; i < R * C; ++i) set(i, (int16_t)(Base + (int16_t)(i % 5))); }
static void blob(unsigned r, unsigned c, int16_t depth) {
    for (int dr = -1; dr <= 1; ++dr)
        for (int dc = -1; dc <= 1; ++dc) {
            const unsigned i = (unsigned)((int)r + dr) * C + (unsigned)((int)c + dc);
            set(i, (int16_t)(goodix_grid_value(grid, i) + (dr || dc ? depth / 2 : depth)));
        }
}
static int frame(void) { return goodix_diff_frame(&s, grid); }
static void idle(unsigned n) { fill(); for (unsigned f = 0; f < n; ++f) frame(); }
static void start(void) {
    goodix_diff_reset(&s, R, C);
    idle(GoodixDiffLearnFrames + 5);
}
// One frame with fingers at (r, c) pairs; n of them.
static int fingers(unsigned n, const unsigned (*at)[2]) {
    fill();
    for (unsigned k = 0; k < n; ++k) blob(at[k][0], at[k][1], -1300);
    return frame();
}

int main(void) {
    static const unsigned A[1][2] = {{4, 30}}, B[1][2] = {{13, 30}}, AB[2][2] = {{4, 30}, {13, 30}};

    // Defaults.
    start();
    CHECK(s.tune.hold == 3 && s.tune.release == 3 && s.tune.tapRelease == 2 && s.tune.rollover == 1);

    // A tap ends after two weak frames; a swipe still after three.
    for (unsigned f = 0; f < 3; ++f) fingers(1, A);
    CHECK(s.pressed && !s.moving && s.presses == 1);
    fill(); frame(); CHECK(s.pressed);
    frame(); CHECK(!s.pressed);
    idle(5);
    for (unsigned c = 30; c >= 18; --c) { static unsigned at[1][2]; at[0][0] = 9; at[0][1] = c; fingers(1, (const unsigned (*)[2])at); }
    CHECK(s.pressed && s.moving && s.presses == 2);
    fill(); frame(); frame(); CHECK(s.pressed);
    frame(); CHECK(!s.pressed);
    idle(5);

    // Rollover: A down, B joins while A is still down. B becomes the press after tune.hold frames, as a new contact.
    start();
    for (unsigned f = 0; f < 3; ++f) fingers(1, A);
    CHECK(s.pressed && s.presses == 1 && s.current.index == 4 * C + 30);
    CHECK(fingers(2, AB) == 0 && s.live.index == 4 * C + 30 && s.rollFrames == 1);   // not pulled to B
    CHECK(fingers(2, AB) == 0 && s.live.index == 4 * C + 30);
    CHECK(fingers(2, AB) == 1 && s.pressed && s.presses == 2 && s.rollovers == 1);    // third frame: B is the press
    CHECK(s.current.index == 13 * C + 30 && s.report.index == 13 * C + 30 && !s.moving && s.ghostActive);
    for (unsigned f = 0; f < 10; ++f) CHECK(fingers(2, AB) == 0);                     // both held: nothing new
    CHECK(s.pressed && s.presses == 2 && s.live.index == 13 * C + 30);
    for (unsigned f = 0; f < 6; ++f) fingers(1, A);                                   // B lifts, A still down
    CHECK(!s.pressed && s.presses == 2 && s.ghostActive);                             // A is not pressed again
    idle(2); CHECK(!s.ghostActive);                                                    // A lifts
    for (unsigned f = 0; f < 3; ++f) fingers(1, A);                                   // A comes back: a new press
    CHECK(s.pressed && s.presses == 3);
    idle(5); CHECK(!s.pressed);

    // A short second tap while the first is held (thumb rolling): it still counts, and the first is not typed twice.
    start();
    for (unsigned f = 0; f < 3; ++f) fingers(1, A);
    for (unsigned f = 0; f < 3; ++f) fingers(2, AB);
    CHECK(s.presses == 2 && s.rollovers == 1);
    idle(6);
    CHECK(!s.pressed && s.presses == 2);

    // A lifts while B is down: B is still a rollover once it has been seen tune.hold frames, A's lift frames included.
    start();
    for (unsigned f = 0; f < 3; ++f) fingers(1, A);
    fingers(2, AB); CHECK(s.rollFrames == 1);
    CHECK(fingers(1, B) == 0 && s.pressed && s.rollFrames == 2);                      // A's first weak frame
    CHECK(fingers(1, B) == 1 && s.presses == 2 && s.rollovers == 1 && s.current.index == 13 * C + 30 && !s.ghostActive);
    idle(5);

    // With a one-frame tap release, A is up before B's hold: B keeps the frames it was seen and starts one frame later.
    start();
    s.tune.tapRelease = 1;
    for (unsigned f = 0; f < 3; ++f) fingers(1, A);
    fingers(2, AB);
    CHECK(fingers(1, B) == 0 && !s.pressed && s.presses == 1 && s.candidate == 2);
    CHECK(fingers(1, B) == 1 && s.presses == 2 && s.current.index == 13 * C + 30);
    idle(5);

    // No rollover: a second finger too close (3 nodes), one wide thumb, a swipe, or rollover off.
    start();
    {
        static const unsigned close[2][2] = {{4, 30}, {7, 30}};
        for (unsigned f = 0; f < 3; ++f) fingers(1, A);
        for (unsigned f = 0; f < 5; ++f) fingers(2, close);
        CHECK(s.rollovers == 0 && s.presses == 1);
        idle(5);
    }
    {
        for (unsigned f = 0; f < 3; ++f) fingers(1, A);
        for (unsigned f = 0; f < 5; ++f) {                                            // a flat thumb from row 4 to row 9
            fill();
            for (unsigned r = 3; r <= 10; ++r)
                for (unsigned c = 29; c <= 31; ++c) {
                    const unsigned i = r * C + c;
                    set(i, (int16_t)(goodix_grid_value(grid, i) + (c == 30 ? -1300 : -650)));
                }
            frame();
        }
        CHECK(s.rollovers == 0);
        idle(5);
    }
    {
        for (unsigned c = 30; c >= 20; --c) { static unsigned at[1][2]; at[0][0] = 4; at[0][1] = c; fingers(1, (const unsigned (*)[2])at); }
        CHECK(s.pressed && s.moving);
        const unsigned before = s.presses;
        static const unsigned swipeB[2][2] = {{4, 20}, {13, 30}};
        for (unsigned f = 0; f < 5; ++f) fingers(2, swipeB);
        CHECK(s.rollovers == 0 && s.presses == before);
        idle(5);
    }
    start();
    s.tune.rollover = 0;
    for (unsigned f = 0; f < 3; ++f) fingers(1, A);
    for (unsigned f = 0; f < 5; ++f) fingers(2, AB);
    CHECK(s.rollovers == 0 && s.presses == 1);
    idle(5);

    // A tuned hold of 2 starts a press on the second frame.
    start();
    s.tune.hold = 2;
    fingers(1, A); CHECK(!s.pressed);
    CHECK(fingers(1, A) == 1 && s.pressed);
    idle(5);

    if (failures) return 1;
    puts("PASS: Goodix typing: tap release 2 frames, swipe release 3, two-finger rollover (new contact, first not repeated, short "
         "second tap kept, B kept as A lifts, frames carried over), no rollover for a close finger, a wide thumb, a swipe or when off, tuned hold");
    return 0;
}
