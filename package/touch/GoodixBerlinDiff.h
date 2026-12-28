// SPDX-License-Identifier: BSD-2-Clause-Patent
// Baseline-difference touch detection on Goodix BerlinD host-computing frames.
// Measured on hardware (V20 recorder, .scratch/log-results/result-v20/export.bin):
// the grid is raw counts (~10600 per node, 18x40 drv-major); a finger is a blob a
// few nodes wide whose difference from the untouched value is about -1400 and lasts
// for many frames; noise is single-frame +-250 spikes, mostly on row 0.
//  - the first GoodixDiffLearnFrames frames are averaged into the baseline (the
//    screen is assumed untouched while iOS boots);
//  - a press starts when the most negative node difference stays at or below
//    -GoodixDiffPress for GoodixDiffHold consecutive frames, and ends when it rises
//    above -GoodixDiffRelease;
//  - each press records its deepest node and the weighted centroid (1/16 node) of
//    the nodes at or below -GoodixDiffRelease within 2 nodes of it;
//  - nodes far from any press drift into the baseline slowly.
// V23 on hardware: one row-0 node sat at -2200 alone for the whole boot and held a
// "press" open, so real touches never started a new one. Hence:
//  - a node counts only with a 4-neighbour at or below -GoodixDiffRelease (a finger
//    covers several nodes); an isolated dip is absorbed into the baseline quickly;
//  - V24 (nobody touching): 13 presses as raw counts in rows 0-2 drifted ~400 counts
//    per minute after power-on, past the +-GoodixDiffDrift band, so the baseline
//    never caught up. Every node away from a press now follows at d/GoodixDiffTrack
//    per frame: a drift of ~0.2 count/frame lags ~13 counts, while a finger (-600
//    within a frame or two) loses only ~5% of its depth before the 3-frame hold;
//  - a press held GoodixDiffStuckFrames frames is taken as a baseline shift: the
//    baseline is reset to the current frame and the press ends.
// V28 recorder (result-v28/export.bin, nobody touching): from 62 to 95 s (boot UI
// animating) every drive line (18 axis) jumps by up to +-500 per frame as a whole,
// tapering towards both ends of the 40 axis, sometimes changing part-way along a
// line. That was every remaining false press. Hence, per frame:
//  - each line's common shift is removed: m = median over the line of d*64/profile,
//    d -= m*profile/64 (profile: the measured taper, goodix_diff_profile40);
//  - a dip counts only with a neighbour at or below -GoodixDiffSupport in an adjacent line
//    (a finger covers 2-3 nodes both ways; a part-line jump stays in its line).
// On the V28 recording this brings the deepest candidate from -950 to -35.
// Fast typing (kaud102): keys typed with two thumbs came out as slide typing, because the contact of a lifting finger was moved to the
// next one. A contact now only goes where a finger can go in the time between two frames (tune.split, goodix_diff_reaches); checked with
// scripts/touch-typing-sim.c. UniXNU/ShengNovatekTouch follows its fingers the same way (predicted position, small radius).
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>

enum {
    GoodixDiffMaxNodes = 1024,
    GoodixDiffLearnFrames = 16,
    GoodixDiffPress = 600,
    GoodixDiffRelease = 300,
    GoodixDiffHold = 3,
    GoodixDiffDrift = 60,
    GoodixDiffRing = 6,
    GoodixDiffStuckFrames = 600,    // ~10-18 s at the measured 32-58 fps (iOS 27 b30b: 1500 held ghost presses ~40 s)
    GoodixDiffStuckMs = 10000,      // the same in time, for callers that set frameUs: 600 frames were only 3.8 s at 158 fps, and two
                                    // real holds were cut off in one session (st=2)
    GoodixDiffTrack = 64,           // baseline follows any slow change at d/64 per frame
    GoodixDiffReleaseFrames = 3,    // V30 swipes: a press ends only after 3 frames above -release
    GoodixDiffShort = 6,            // presses shorter than this many frames are counted (split swipes)
    GoodixDiffFollow = 6,           // a press follows its finger within this many nodes per frame (V56: swipes up
                                    // from the bottom jumped back to a -300..-490 dip on the bottom line as the
                                    // finger lifted, so scrolling stuttered and reversed)
    GoodixDiffStep = 2,             // ... and within this many when its depth is short of a press
    GoodixDiffSlop = 8,             // 1/16 node (~2.1 pt each, ~17 pt): a press reports its touch-down point until it
                                    // moves this far (V58: 16 of 29 taps wandered 10-47 pt, so iOS saw swipes)
    GoodixDiffFade16 = 8,           // and, until then, ignores frames shallower than Fade16/16 of its deepest: the
                                    // centroid of a finger rolling off a tap shifted up to half a node
    GoodixDiffCentroidFloor = 150,  // centroid weight is depth minus this, so a node joins it gradually (a node
                                    // crossing -300 with its whole depth moved it up to half a node, ~17 pt)
    GoodixDiffMaxDepth = 2500,      // iOS 27 b30b: real taps -1250..-1630, the ghost taps after heavy tapping -1670..-4700;
                                    // a press never starts deeper than this
    GoodixDiffNoiseNodes = 40,      // a fingertip is ~9 nodes at or below -release, a flat thumb ~20: more is panel noise
    GoodixDiffRelearnFrames = 90,   // that many noisy frames in a row with no press: the baseline is taken again
    GoodixDiffTapReleaseFrames = 2, // a press still inside its slop (a tap, a key) ends after this many weak frames; a moving
                                    // press keeps GoodixDiffReleaseFrames. iOS commits a keyboard key on lift, so the lift
                                    // debounce is added to every keystroke
    GoodixDiffRollApart = 4,        // a second finger this many nodes (Chebyshev) or more from a tap's own finger, with a
                                    // shallower node half-way between them, is a second contact, not the first one sliding
    GoodixDiffLight = 450,          // a light tap: V58's recorder has 8 taps in 2 s on one key that reached only -445..-604 and typed
                                    // nothing. A dip this deep starts a press too, once it has lasted GoodixDiffLightUs, unless
                                    // it lies on the panel's rim, where the hand and noise make such dips
    GoodixDiffLightUs = 24000,
    GoodixDiffLightKeepUs = 200000, // the baseline waits this long under such a dip (it took 14 % of a 60 ms tap); then it follows again
    GoodixDiffLightNodes = 16,      // nodes at or below -release in the frame: more is a palm or noise, not a light fingertip
    GoodixDiffSupport = 150,        // adjacent-line neighbour depth that backs a dip (an edge
                                    // tap in V20: -1124 on the edge line, -200..-245 next to it)
};

// Tunables (goodix_diff_reset sets the defaults; AmethystTouchEvents.cpp reads boot arguments over them).
struct GoodixDiffTuning {
    unsigned hold;          // frames at or below -GoodixDiffPress that start a press (GoodixDiffHold)
    unsigned lifted;        // a finger that lifts after this many such frames, at rest and off the rim, was a tap (0: no; goodix_diff_pace)
    unsigned release;       // weak frames that end a moving press (GoodixDiffReleaseFrames)
    unsigned tapRelease;    // weak frames that end a press still inside its slop (GoodixDiffTapReleaseFrames)
    unsigned rollover;      // 1: a second finger on a tap ends the tap and starts its own press (typing with two thumbs)
                            // 2: a second finger is a second contact, down and moving at the same time as the first (pinch)
    unsigned split;         // with rollover = 2: a finger that lands while another lifts is a new contact, never the old one jumping
                            // to it (goodix_diff_reaches); 0: any finger-deep node within GoodixDiffFollow continues a contact
    unsigned light;         // depth that starts a press when it lasts (GoodixDiffLight); 0: only -GoodixDiffPress does
    unsigned stuckMs;       // a press held still this long is a baseline shift (GoodixDiffStuckMs); used when frameUs is known
};

struct GoodixDiffPress { uint16_t index; int16_t value; uint16_t row16, col16; };
// The second contact (tune.rollover = 2). serial is its number among all presses; the first contact's is GoodixDiffState.serial.
struct GoodixDiffSecond {
    int down, moving;
    unsigned serial, weak, held;
    struct GoodixDiffPress current, live, report;
    int vr, vc;                                 // movement in the last frame, 1/16 node
    int downRow16, downCol16, roaming;          // where it came down; it has gone GoodixDiffRoam from there
};
struct GoodixDiffState {
    unsigned nodes, rows, cols, learned, frames, active, presses, candidate, held, stuck, isolated, weak, shorts;
    unsigned noisy, toodeep, relearn, noisyRun;    // iOS 27 b31: frames refused as noise / too deep, baseline retakes
    struct GoodixDiffTuning tune;
    // Rollover (typing): a second finger seen while a tap is down. rollAt is its deepest node, rollFrames how many frames in a
    // row it has been finger-deep; ghost is the node of a tap that a rollover ended while its finger was still down, kept out
    // of every search until that finger lifts so it neither restarts nor pulls the new press back.
    unsigned rollAt, rollFrames, rollovers, ghost, ghostActive;
    int32_t sum[GoodixDiffMaxNodes];
    int32_t base[GoodixDiffMaxNodes];
    int32_t d[GoodixDiffMaxNodes];              // this frame's difference, line shift removed
    int pressed;
    int16_t peak; uint16_t peakIndex;           // this frame's most negative difference
    int16_t extreme; uint16_t extremeIndex;     // most negative ever
    struct GoodixDiffPress current;             // the deepest point of the current press
    struct GoodixDiffPress live;                // this frame's position while pressed (follows a moving finger)
    struct GoodixDiffPress report;              // the position iOS gets: live past the slop, held while the finger fades
    int moving;                                 // the press has left its slop
    struct GoodixDiffPress ring[GoodixDiffRing];// last presses, newest at (presses-1) % ring
    unsigned serial;                            // the current press's number (== presses until a second contact joins)
    struct GoodixDiffSecond two;
    unsigned pairs, promotions;                 // second contacts begun; first contact lifted while the second stayed
    unsigned frameUs;                           // set by the caller before each frame: time since the last one, 0 = not known
    int vr, vc;                                 // the first contact's movement in the last frame, 1/16 node
    int downRow16, downCol16, roaming;          // where the first contact came down; it has gone GoodixDiffRoam from there
    struct GoodixDiffPress landing;             // that finger in the last frame
    int candidateRow16, candidateCol16;         // where the finger that is about to become a press was in the last frame
    unsigned rival;                             // the other finger's node while one contact's centroid is taken (nodes: none)
    unsigned stillUs, stillRow16, stillCol16;   // how long the first contact has stayed within a node of this spot
    unsigned lightUs, lightFrames, lightAt;     // how long a dip of tune.light has lasted, in how many frames, and where it is
    unsigned lights, faint;                     // presses begun that way; dips of tune.light or more that ended without a press
    unsigned splits;                            // times a contact was kept from jumping to another finger (counted once per finger)
    int splitSeen;
};

static inline void goodix_diff_reset(struct GoodixDiffState *s, unsigned rows, unsigned cols) {
    memset(s, 0, sizeof *s);
    s->tune.hold = GoodixDiffHold; s->tune.release = GoodixDiffReleaseFrames;
    s->tune.tapRelease = GoodixDiffTapReleaseFrames; s->tune.rollover = 1;
    s->tune.split = 1; s->tune.stuckMs = GoodixDiffStuckMs; s->tune.light = GoodixDiffLight; s->rival = GoodixDiffMaxNodes;
    if (rows * cols <= GoodixDiffMaxNodes) { s->rows = rows; s->cols = cols; s->nodes = rows * cols; }
}
static inline int16_t goodix_grid_value(const uint8_t *grid, unsigned i) {
    return (int16_t)(uint16_t)(grid[2 * i] | grid[2 * i + 1] << 8);
}
static inline int32_t goodix_abs32(int32_t v) { return v < 0 ? -v : v; }

// V28's line-noise taper along the 40 axis, x64 (1.0 = 64).
static const uint8_t goodix_diff_profile40[40] = {
    50, 54, 54, 57, 58, 57, 60, 61, 62, 61, 63, 61, 64, 64, 64, 64, 62, 63, 61, 62,
    63, 63, 62, 61, 60, 59, 58, 57, 55, 53, 52, 50, 49, 46, 46, 44, 42, 41, 39, 37};
static inline int32_t goodix_diff_weight(const struct GoodixDiffState *s, unsigned c) {
    return s->cols == 40 ? goodix_diff_profile40[c] : 64;
}
// iOS 27 gpu15/gpu16 recorder (the Settings "freeze", .scratch/recovery-gpu1[56]*/export.bin): in a
// noise episode each drive line also bends along the 40 axis, by a different slope per line (-80 at
// one end, -1240 at the other) and sometimes with a step of ~800 part-way along. After the taper,
// 80-150 nodes per frame stayed at or below -300, so every frame, real fingers included, was refused
// as noise. What is left of each line is removed with a running median of GoodixDiffLineWindow nodes
// along the line (the window stays inside it at the ends): a fingertip covers 2-4 of the 9 nodes,
// so it cannot move the median, while bends and steps are followed. Replaying both recordings
// through this detector: frames refused as noise 755 -> 1 and 876 -> 0; all 8 real taps start at
// the same frames, 778..1265 deep; no new press (a 5-run piecewise-linear fit smeared the step into
// a false press, wider windows let edge noise through).
enum { GoodixDiffLineWindow = 9 };
static inline void goodix_diff_line_bend(int32_t *d, unsigned cols) {
    enum { W = GoodixDiffLineWindow };
    if (cols < W || cols > 64) return;
    int32_t fit[64];
    for (unsigned c = 0; c < cols; ++c) {
        unsigned a = c < W / 2 ? 0 : c - W / 2;
        if (a + W > cols) a = cols - W;
        int32_t q[W];
        for (unsigned n = 0; n < W; ++n) {               // insertion sort of the window
            int32_t v = d[a + n];
            unsigned k = n;
            while (k && q[k - 1] > v) { q[k] = q[k - 1]; --k; }
            q[k] = v;
        }
        fit[c] = q[W / 2];
    }
    for (unsigned c = 0; c < cols; ++c) d[c] -= fit[c];
}

// s->d = grid - base with each line's common shift removed.
static inline void goodix_diff_compute(struct GoodixDiffState *s, const uint8_t *grid) {
    int32_t q[GoodixDiffMaxNodes < 64 ? GoodixDiffMaxNodes : 64];
    for (unsigned r = 0; r < s->rows; ++r) {
        int32_t *d = s->d + r * s->cols;
        const unsigned n = s->cols < 64 ? s->cols : 64;
        for (unsigned c = 0; c < s->cols; ++c) d[c] = goodix_grid_value(grid, r * s->cols + c) - s->base[r * s->cols + c];
        for (unsigned c = 0; c < n; ++c) {               // insertion sort of d*64/w
            int32_t v = d[c] * 64 / goodix_diff_weight(s, c);
            unsigned k = c;
            while (k && q[k - 1] > v) { q[k] = q[k - 1]; --k; }
            q[k] = v;
        }
        const int32_t m = n ? (n & 1 ? q[n / 2] : (q[n / 2 - 1] + q[n / 2]) / 2) : 0;
        for (unsigned c = 0; c < s->cols; ++c) d[c] -= m * goodix_diff_weight(s, c) / 64;
        goodix_diff_line_bend(d, s->cols);
    }
}

// Weighted centroid (1/16 node) of the nodes deeper than -GoodixDiffCentroidFloor around `at`, each by its depth past the floor.
static inline void goodix_diff_centroid(const struct GoodixDiffState *s, const uint8_t *grid,
    unsigned at, struct GoodixDiffPress *p) {
    (void)grid;
    const int r0 = (int)(at / s->cols), c0 = (int)(at % s->cols);
    int64_t w = 0, wr = 0, wc = 0;
    for (int r = r0 - 2; r <= r0 + 2; ++r) {
        if (r < 0 || r >= (int)s->rows) continue;
        for (int c = c0 - 2; c <= c0 + 2; ++c) {
            if (c < 0 || c >= (int)s->cols) continue;
            const unsigned i = (unsigned)r * s->cols + (unsigned)c;
            int32_t d = s->d[i];
            if (d > -GoodixDiffCentroidFloor) continue;
            if (s->rival < s->nodes) {                      // nodes nearer to the other finger belong to it
                const int rr = r - (int)(s->rival / s->cols), rc = c - (int)(s->rival % s->cols);
                if (rr * rr + rc * rc < (r - r0) * (r - r0) + (c - c0) * (c - c0)) continue;
            }
            const int32_t k = -d - GoodixDiffCentroidFloor;
            w += k; wr += (int64_t)k * r; wc += (int64_t)k * c;
        }
    }
    p->row16 = (uint16_t)(w ? wr * 16 / w : r0 * 16);
    p->col16 = (uint16_t)(w ? wc * 16 / w : c0 * 16);
}

static inline int32_t goodix_diff_at(const struct GoodixDiffState *s, const uint8_t *grid, unsigned i) {
    (void)grid;
    return s->d[i];
}
// A dip is backed by a finger-sized blob: a node at or below -GoodixDiffSupport in an
// adjacent line (rows r-1, r+1; columns c-1..c+1).
static inline int goodix_diff_supported(const struct GoodixDiffState *s, const uint8_t *grid, unsigned i) {
    const int r = (int)(i / s->cols), c = (int)(i % s->cols);
    for (int rr = r - 1; rr <= r + 1; rr += 2) {
        if (rr < 0 || rr >= (int)s->rows) continue;
        for (int cc = c - 1; cc <= c + 1; ++cc)
            if (cc >= 0 && cc < (int)s->cols && goodix_diff_at(s, grid, (unsigned)rr * s->cols + (unsigned)cc) <= -GoodixDiffSupport)
                return 1;
    }
    return 0;
}

// Chebyshev distance in nodes between two grid indices.
static inline int goodix_diff_apart(const struct GoodixDiffState *s, unsigned a, unsigned b) {
    const int dr = (int)(a / s->cols) - (int)(b / s->cols), dc = (int)(a % s->cols) - (int)(b % s->cols);
    const int ar = dr < 0 ? -dr : dr, ac = dc < 0 ? -dc : dc;
    return ar > ac ? ar : ac;
}
// A node under the finger of a tap that a rollover ended (still down): no search takes it.
static inline int goodix_diff_ghosted(const struct GoodixDiffState *s, unsigned i) {
    return s->ghostActive && goodix_diff_apart(s, i, s->ghost) <= GoodixDiffStep;
}
// The ghost follows its finger (deepest node within GoodixDiffStep) and ends once nothing there is at or below -release.
static inline void goodix_diff_ghost_track(struct GoodixDiffState *s) {
    if (!s->ghostActive) return;
    int32_t deepest = 0; unsigned deepestAt = s->ghost;
    for (unsigned i = 0; i < s->nodes; ++i)
        if (goodix_diff_apart(s, i, s->ghost) <= GoodixDiffStep && s->d[i] < deepest) { deepest = s->d[i]; deepestAt = i; }
    if (deepest > -GoodixDiffRelease) s->ghostActive = 0;
    else s->ghost = deepestAt;
}
// Typing with two thumbs: the next key goes down before the last one is up. With one contact, the old detector either let the
// press jump to the new finger (iOS saw the first key slide onto the second and typed one letter) or ignored it until the first
// lifted (a short second tap was lost). While a press is still a tap, a second finger-deep, supported dip at least
// GoodixDiffRollApart nodes from it, with a shallower node half-way between (two blobs, not one wide thumb), is tracked; after
// tune.hold frames it ends the tap and becomes a press of its own. Returns its node, or s->nodes when there is none.
// With tune.rollover = 2 the pinch's fingers may be GoodixDiffPairApart nodes apart, and the node half-way must be clearly
// shallower than both (5/8), since between two close fingertips it is deeper than a press alone would be.
enum { GoodixDiffPairApart = 3 };
static inline unsigned goodix_diff_second(const struct GoodixDiffState *s, const uint8_t *grid) {
    const unsigned own = s->live.index;
    const int two = s->tune.rollover == 2;
    int32_t best = 0; unsigned bestAt = s->nodes;
    for (unsigned i = 0; i < s->nodes; ++i) {
        const int32_t d = s->d[i];
        if (d > -GoodixDiffPress || d >= best || d < -GoodixDiffMaxDepth) continue;
        if (goodix_diff_apart(s, i, own) < (two ? GoodixDiffPairApart : GoodixDiffRollApart) || goodix_diff_ghosted(s, i)) continue;
        if (!goodix_diff_supported(s, grid, i)) continue;
        const unsigned mr = (i / s->cols + own / s->cols) / 2, mc = (i % s->cols + own % s->cols) / 2;
        const int32_t mid = s->d[mr * s->cols + mc], shallow = d > s->d[own] ? d : s->d[own];
        if (two ? mid * 8 <= shallow * 5 : mid <= -GoodixDiffPress) continue;   // one blob from here to there
        best = d; bestAt = i;
    }
    return bestAt;
}

// Telling a moving finger from the next one landing (tune.split). In fast typing one key's finger lifts in the same 10-20 ms in which
// the next key's lands, often 2-5 nodes away. The old rule (any finger-deep node within GoodixDiffFollow of the last position) then let
// the contact jump there: one finger sliding from key to key, which iOS takes for slide-to-type. A finger cannot do that: from rest,
// 1.5 nodes (5.8 mm) in one 6 ms frame would be 30 g. So a contact continues only within a reach of where its last movement takes it.
// A contact that has already gone GoodixDiffRoam from where it came down is a swipe, not a key: it gets more room, so that turning
// round or a missed frame does not break it. weak: frames since its position was last taken; frameUs 0 (not known): no limit.
enum { GoodixDiffRoam = 32 };
static inline int goodix_diff_reach16(const struct GoodixDiffState *s, int roaming, int vr, int vc, unsigned weak) {
    const int ar = vr < 0 ? -vr : vr, ac = vc < 0 ? -vc : vc, speed = ar > ac ? ar : ac;
    const unsigned us = roaming ? s->frameUs * (weak + 1) : s->frameUs;
    if (!us || us > 50000) return GoodixDiffFollow * 16;
    if (roaming) return (us <= 9000 ? 40 : us <= 14000 ? 64 : GoodixDiffFollow * 16) + speed;
    return (us <= 9000 ? 24 : us <= 25000 ? 32 : 64) + speed;
}
static inline int goodix_diff_roams(const struct GoodixDiffPress *p, int row16, int col16) {
    const int dr = (int)p->row16 - row16, dc = (int)p->col16 - col16;
    return dr >= GoodixDiffRoam || -dr >= GoodixDiffRoam || dc >= GoodixDiffRoam || -dc >= GoodixDiffRoam;
}
// The shallowest difference on the straight line between two nodes (themselves excluded): how deep the saddle between two blobs is.
static inline int32_t goodix_diff_saddle(const struct GoodixDiffState *s, unsigned a, unsigned b) {
    const int n = goodix_diff_apart(s, a, b);
    const int ar = (int)(a / s->cols), ac = (int)(a % s->cols), br = (int)(b / s->cols), bc = (int)(b % s->cols);
    int32_t shallow = INT32_MIN;
    for (int k = 1; k < n; ++k) {
        const int r = (2 * (ar * (n - k) + br * k) + n) / (2 * n), c = (2 * (ac * (n - k) + bc * k) + n) / (2 * n);
        const int32_t d = s->d[(unsigned)r * s->cols + (unsigned)c];
        if (d > shallow) shallow = d;
    }
    return n > 1 ? shallow : (s->d[a] > s->d[b] ? s->d[a] : s->d[b]);
}
// The deepest node of a blob: nothing next to it is deeper, nor anything 2 nodes away unless a clear saddle (half as deep) lies between:
// two thumbs side by side on neighbouring keys are only 2 nodes apart one way.
static inline int goodix_diff_top(const struct GoodixDiffState *s, unsigned i) {
    const int r0 = (int)(i / s->cols), c0 = (int)(i % s->cols);
    for (int r = r0 - 2; r <= r0 + 2; ++r)
        for (int c = c0 - 2; c <= c0 + 2; ++c) {
            if (r < 0 || r >= (int)s->rows || c < 0 || c >= (int)s->cols) continue;
            const unsigned j = (unsigned)r * s->cols + (unsigned)c;
            if (s->d[j] > s->d[i] || (s->d[j] == s->d[i] && j >= i)) continue;
            if (goodix_diff_apart(s, i, j) < 2 || goodix_diff_saddle(s, i, j) * 2 <= s->d[i]) return 0;
        }
    return 1;
}
// Whether a contact last at `live`, moving by (vr, vc) a frame and `weak` frames without a position, can be at blob top i now.
static inline int goodix_diff_reaches(const struct GoodixDiffState *s, const struct GoodixDiffPress *live, int vr, int vc, int roaming,
    unsigned weak, unsigned i) {
    const int apart = goodix_diff_apart(s, i, live->index);
    if (apart > GoodixDiffFollow) return 0;
    struct GoodixDiffPress here;
    goodix_diff_centroid(s, 0, i, &here);
    const int dr = (int)here.row16 - live->row16 - vr, dc = (int)here.col16 - live->col16 - vc;
    const int ar = dr < 0 ? -dr : dr, ac = dc < 0 ? -dc : dc, off = ar > ac ? ar : ac;     // from where its movement takes it
    if (s->d[i] > -GoodixDiffPress && apart > GoodixDiffStep && off > GoodixDiffStep * 16 + 8) return 0;
    if (off <= goodix_diff_reach16(s, roaming, vr, vc, weak)) return 1;
    // A wide thumb is a plateau whose deepest node flips from one side to the other, with no saddle between them.
    return apart <= GoodixDiffStep + 1 && s->d[live->index] <= -GoodixDiffPress && goodix_diff_saddle(s, live->index, i) * 4 <= s->d[i] * 3;
}
// The one contact's node this frame: the deepest blob top it can have reached; depth 0 (a weak frame) when there is none.
static inline void goodix_diff_single(const struct GoodixDiffState *s, const uint8_t *grid, unsigned *at, int32_t *low) {
    *at = s->live.index; *low = 0;
    for (unsigned i = 0; i < s->nodes; ++i) {
        const int32_t d = s->d[i];
        if (d > -GoodixDiffRelease || d >= *low || goodix_diff_apart(s, i, s->live.index) > GoodixDiffFollow) continue;
        if (!goodix_diff_supported(s, grid, i) || !goodix_diff_top(s, i) || !goodix_diff_reaches(s, &s->live, s->vr, s->vc, s->roaming, s->weak, i)) continue;
        *low = d; *at = i;
    }
    if (*low < INT16_MIN) *low = INT16_MIN;
}
// The deepest finger that is none of the contacts (at[k], depth low[k]; 0: weak this frame). Next to a contact still down it must be a
// blob of its own, as in goodix_diff_second; a contact that is lifting has no such say, for its last trace always runs into the new blob.
static inline unsigned goodix_diff_newcomer(const struct GoodixDiffState *s, const uint8_t *grid, unsigned count,
    const unsigned at[2], const int32_t low[2]) {
    int32_t best = 0; unsigned bestAt = s->nodes;
    for (unsigned i = 0; i < s->nodes; ++i) {
        const int32_t d = s->d[i];
        if (d > -GoodixDiffPress || d >= best || d < -GoodixDiffMaxDepth) continue;
        if (!goodix_diff_supported(s, grid, i) || !goodix_diff_top(s, i)) continue;
        int own = 0;
        for (unsigned k = 0; k < count && !own; ++k) {
            const int apart = goodix_diff_apart(s, i, at[k]);
            if (low[k] > -GoodixDiffPress) { own = low[k] < 0 ? apart < GoodixDiffPairApart : apart < GoodixDiffStep; continue; }
            own = apart < 2 || goodix_diff_saddle(s, i, at[k]) * 8 <= (d > low[k] ? d : low[k]) * (apart < GoodixDiffPairApart ? 4 : 5);
        }
        if (own) continue;
        best = d; bestAt = i;
    }
    return bestAt;
}

// The nearest other blob around a contact's node, also one still landing or lifting, for the contact's centroid to leave out: its edge
// inside the contact's 5x5 window dragged a still finger half a key and out of its slop.
static inline unsigned goodix_diff_beside(const struct GoodixDiffState *s, const uint8_t *grid, unsigned at) {
    int best = 5; unsigned bestAt = s->nodes;
    for (unsigned i = 0; i < s->nodes; ++i) {
        if (s->d[i] > -GoodixDiffRelease) continue;
        const int apart = goodix_diff_apart(s, i, at);
        if (apart < 2 || apart >= best || !goodix_diff_supported(s, grid, i) || !goodix_diff_top(s, i)) continue;
        if (goodix_diff_saddle(s, i, at) * 8 <= (s->d[i] > s->d[at] ? s->d[i] : s->d[at]) * 5) continue;
        best = apart; bestAt = i;
    }
    return bestAt;
}

static inline int goodix_diff_dist2(const struct GoodixDiffState *s, unsigned a, unsigned b) {
    const int dr = (int)(a / s->cols) - (int)(b / s->cols), dc = (int)(a % s->cols) - (int)(b % s->cols);
    return dr * dr + dc * dc;
}
// Two contacts down: this frame's separate peaks (a supported node at or below -release, deepest within 2 nodes) are given to the
// two contacts so that the total movement is least. A contact takes no peak out of its reach (the single-finger limits) and gets
// depth 0, a weak frame, when none is left: a lifted finger, or two that slid together into one blob.
enum { GoodixDiffPeaks = 8, GoodixDiffNoPeak = 1000 };
static inline void goodix_diff_pair(const struct GoodixDiffState *s, const uint8_t *grid, unsigned at[2], int32_t low[2]) {
    unsigned peak[GoodixDiffPeaks], n = 0;
    const unsigned own[2] = {s->live.index, s->two.live.index};
    for (unsigned i = 0; i < s->nodes; ++i) {
        const int32_t d = s->d[i];
        if (d > -GoodixDiffRelease || !goodix_diff_supported(s, grid, i)) continue;
        if (goodix_diff_apart(s, i, own[0]) > GoodixDiffFollow && goodix_diff_apart(s, i, own[1]) > GoodixDiffFollow) continue;
        const int r0 = (int)(i / s->cols), c0 = (int)(i % s->cols);
        int top = s->tune.split ? goodix_diff_top(s, i) : 1;
        for (int r = r0 - 2; r <= r0 + 2 && top && !s->tune.split; ++r)
            for (int c = c0 - 2; c <= c0 + 2 && top; ++c) {
                if (r < 0 || r >= (int)s->rows || c < 0 || c >= (int)s->cols) continue;
                const unsigned j = (unsigned)r * s->cols + (unsigned)c;
                if (s->d[j] < d || (s->d[j] == d && j < i)) top = 0;
            }
        if (!top) continue;
        if (n < GoodixDiffPeaks) { peak[n++] = i; continue; }
        unsigned weakest = 0;
        for (unsigned k = 1; k < n; ++k) if (s->d[peak[k]] > s->d[peak[weakest]]) weakest = k;
        if (d < s->d[peak[weakest]]) peak[weakest] = i;
    }
    int cost[2][GoodixDiffPeaks + 1];
    for (unsigned k = 0; k < 2; ++k) {
        for (unsigned j = 0; j < n; ++j) {
            const int apart = goodix_diff_apart(s, peak[j], own[k]);
            const int reach = s->tune.split
                ? (k ? goodix_diff_reaches(s, &s->two.live, s->two.vr, s->two.vc, s->two.roaming, s->two.weak, peak[j])
                   : goodix_diff_reaches(s, &s->live, s->vr, s->vc, s->roaming, s->weak, peak[j]))
                : apart <= GoodixDiffStep || (apart <= GoodixDiffFollow && s->d[peak[j]] <= -GoodixDiffPress);
            cost[k][j] = reach ? goodix_diff_dist2(s, peak[j], own[k]) : 4 * GoodixDiffNoPeak;
        }
        cost[k][n] = GoodixDiffNoPeak;
    }
    unsigned pick[2] = {n, n}; int best = 2 * GoodixDiffNoPeak;
    for (unsigned a = 0; a <= n; ++a)
        for (unsigned b = 0; b <= n; ++b)
            if ((a != b || a == n) && cost[0][a] + cost[1][b] < best) { best = cost[0][a] + cost[1][b]; pick[0] = a; pick[1] = b; }
    for (unsigned k = 0; k < 2; ++k) {
        at[k] = pick[k] < n ? peak[pick[k]] : own[k];
        low[k] = pick[k] < n ? (s->d[at[k]] < INT16_MIN ? INT16_MIN : s->d[at[k]]) : 0;
    }
}
// The second contact's frame: the first one's rules (weak frames, tap slop, fade) on its own peak.
static inline void goodix_diff_second_frame(struct GoodixDiffState *s, const uint8_t *grid, unsigned at, int32_t low) {
    struct GoodixDiffSecond *t = &s->two;
    ++t->held;
    if (low > -GoodixDiffRelease) {
        if (++t->weak >= (t->moving ? s->tune.release : s->tune.tapRelease)) {
            if (t->held < GoodixDiffShort) ++s->shorts;
            t->down = 0;
        }
        return;
    }
    t->weak = 0;
    const struct GoodixDiffPress was = t->live;
    t->live.index = (uint16_t)at; t->live.value = (int16_t)low;
    goodix_diff_centroid(s, grid, at, &t->live);
    t->vr = (int)t->live.row16 - (int)was.row16; t->vc = (int)t->live.col16 - (int)was.col16;
    t->roaming |= goodix_diff_roams(&t->live, t->downRow16, t->downCol16);
    if (low < t->current.value) t->current = t->live;
    if (!t->moving && (int32_t)t->live.value * 16 <= (int32_t)t->current.value * GoodixDiffFade16) {
        const int dr = (int)t->live.row16 - (int)t->report.row16, dc = (int)t->live.col16 - (int)t->report.col16;
        if (dr >= GoodixDiffSlop || -dr >= GoodixDiffSlop || dc >= GoodixDiffSlop || -dc >= GoodixDiffSlop) t->moving = 1;
    }
    if (t->moving) t->report = t->live;
    s->ring[(t->serial - 1) % GoodixDiffRing] = t->current;
}

// Returns 1 when this frame started a new press.
// The frame counts above in time. Frames come every 6 ms, or every 12-13 ms while the poller is slow (nothing touched for a while): kaud115's
// recording has 2 of 244 typed keys that were down for only 3 slow frames and started no press. A finger that lifts after two slow frames
// counts too (tune.lifted). A lift needs about the same time either way, so that a swipe is not cut by a short dip. Call before each
// frame, with frameUs set.
enum { GoodixDiffSlowUs = 9000 };
static inline void goodix_diff_pace(struct GoodixDiffState *s) {
    const int fast = s->frameUs && s->frameUs < GoodixDiffSlowUs;
    s->tune.lifted = fast ? 0 : 2; s->tune.release = fast ? 5 : 3; s->tune.tapRelease = fast ? 3 : 2;
}
static inline int goodix_diff_frame(struct GoodixDiffState *s, const uint8_t *grid) {
    if (!s->nodes || !grid) return 0;
    ++s->frames;
    if (s->learned < GoodixDiffLearnFrames) {
        for (unsigned i = 0; i < s->nodes; ++i) s->sum[i] += goodix_grid_value(grid, i);
        if (++s->learned == GoodixDiffLearnFrames)
            for (unsigned i = 0; i < s->nodes; ++i) s->base[i] = s->sum[i] / GoodixDiffLearnFrames;
        return 0;
    }
    goodix_diff_compute(s, grid);
    goodix_diff_ghost_track(s);
    int32_t low = 0; unsigned at = 0, lone = 0, deep = 0;
    for (unsigned i = 0; i < s->nodes; ++i) {
        int32_t d = goodix_diff_at(s, grid, i);
        if (d <= -GoodixDiffRelease) ++deep;
        if (goodix_diff_ghosted(s, i)) continue;
        if (d < low && d <= -GoodixDiffRelease && !goodix_diff_supported(s, grid, i)) {
            lone = 1;                                       // lone dip: not a finger
            continue;
        }
        if (d < low) { low = d; at = i; }
    }
    s->isolated += lone;                                    // frames that had a lone dip
    if (low < INT16_MIN) low = INT16_MIN;
    s->peak = (int16_t)low; s->peakIndex = (uint16_t)at;
    if (low < s->extreme) { s->extreme = (int16_t)low; s->extremeIndex = (uint16_t)at; }
    // iOS 27 b31 (ghost taps after heavy tapping, at any brightness): a frame with a dip deeper than any finger, or with dips spread
    // over more nodes than a finger covers, starts no press; a run of them with no press open is a stale baseline, taken again.
    const int noisy = deep > GoodixDiffNoiseNodes || low < -GoodixDiffMaxDepth;
    if (noisy) { ++s->noisy; if (low < -GoodixDiffMaxDepth) ++s->toodeep; }
    if (!s->pressed && noisy) {
        if (++s->noisyRun >= GoodixDiffRelearnFrames) {
            for (unsigned i = 0; i < s->nodes; ++i) s->base[i] = goodix_grid_value(grid, i);
            ++s->relearn; s->noisyRun = 0; s->candidate = 0;
            return 0;
        }
    } else s->noisyRun = 0;
    // While pressed, only the finger's own neighbourhood counts: the deepest supported node within
    // GoodixDiffFollow of the live position. A far dip neither moves the press nor keeps it alive.
    // A second finger on a tap (rollover): tracked here, and kept out of the tap's own search below so it cannot pull the tap.
    // With tune.rollover = 2 also while the first finger moves, until the second contact is down.
    const int split = s->tune.split && s->tune.rollover == 2;
    if (s->pressed && split) {
        // Every contact first takes the blob it can have reached; what is left over is a finger of its own.
        unsigned peaks[2] = {0, 0}; int32_t depths[2] = {0, 0};
        const unsigned count = s->two.down ? 2 : 1;
        if (s->two.down) goodix_diff_pair(s, grid, peaks, depths);
        else goodix_diff_single(s, grid, &peaks[0], &depths[0]);
        const unsigned second = noisy ? s->nodes : goodix_diff_newcomer(s, grid, count, peaks, depths);
        if (second == s->nodes) { s->rollFrames = 0; s->splitSeen = 0; }
        else {
            s->rollFrames = s->rollFrames && goodix_diff_apart(s, second, s->rollAt) <= GoodixDiffStep ? s->rollFrames + 1 : 1;
            s->rollAt = second;
            // The old rule would have moved a contact with no finger of its own here.
            for (unsigned k = 0; k < count; ++k)
                if (!s->splitSeen && !depths[k] && goodix_diff_apart(s, second, peaks[k]) <= GoodixDiffFollow) { s->splitSeen = 1; ++s->splits; }
        }
        if (s->two.down) {
            s->rival = goodix_diff_beside(s, grid, peaks[1]);
            goodix_diff_second_frame(s, grid, peaks[1], depths[1]);
        }
        at = peaks[0]; low = depths[0];
        s->rival = goodix_diff_beside(s, grid, at);
    } else if (s->pressed && s->tune.rollover && (s->tune.rollover == 2 ? !s->two.down : !s->moving) && !noisy) {
        const unsigned second = goodix_diff_second(s, grid);
        if (second == s->nodes) s->rollFrames = 0;
        else {
            s->rollFrames = s->rollFrames && goodix_diff_apart(s, second, s->rollAt) <= GoodixDiffStep ? s->rollFrames + 1 : 1;
            s->rollAt = second;
        }
    } else s->rollFrames = 0;
    if (s->pressed && split) {
    } else if (s->pressed && s->two.down) {
        unsigned peaks[2]; int32_t depths[2];
        goodix_diff_pair(s, grid, peaks, depths);
        at = peaks[0]; low = depths[0];
        goodix_diff_second_frame(s, grid, peaks[1], depths[1]);
    } else if (s->pressed) {
        const int lr = (int)(s->live.index / s->cols), lc = (int)(s->live.index % s->cols);
        int32_t near = 0; unsigned nearAt = s->live.index;
        for (unsigned i = 0; i < s->nodes; ++i) {
            const int r = (int)(i / s->cols), c = (int)(i % s->cols);
            if (r < lr - GoodixDiffFollow || r > lr + GoodixDiffFollow || c < lc - GoodixDiffFollow || c > lc + GoodixDiffFollow) continue;
            if (goodix_diff_ghosted(s, i)) continue;
            if (s->rollFrames && goodix_diff_apart(s, i, s->rollAt) <= GoodixDiffStep) continue;
            int32_t d = goodix_diff_at(s, grid, i);
            if (d < near && d <= -GoodixDiffRelease && !goodix_diff_supported(s, grid, i)) continue;
            // Farther than GoodixDiffStep a node must be finger-deep: a lifting finger fades, and the
            // bottom line stays -300..-480 along its length after a swipe leaves it (V56).
            if (d > -GoodixDiffPress && (r < lr - GoodixDiffStep || r > lr + GoodixDiffStep ||
                c < lc - GoodixDiffStep || c > lc + GoodixDiffStep)) continue;
            if (d < near) { near = d; nearAt = i; }
        }
        low = near < INT16_MIN ? INT16_MIN : near; at = nearAt;
    }
    int started = 0, joined = 0;
    if (s->pressed && s->tune.rollover == 2 && !s->two.down && s->rollFrames >= s->tune.hold) {
        // A second contact joins; the first goes on below with its own peak.
        struct GoodixDiffSecond *t = &s->two;
        const unsigned rival = s->rival;
        memset(t, 0, sizeof *t);
        s->rival = split ? goodix_diff_beside(s, grid, s->rollAt) : s->nodes;
        t->down = 1; t->serial = ++s->presses; ++s->pairs; joined = 1;
        t->live.index = (uint16_t)s->rollAt; t->live.value = (int16_t)(s->d[s->rollAt] < INT16_MIN ? INT16_MIN : s->d[s->rollAt]);
        goodix_diff_centroid(s, grid, s->rollAt, &t->live);
        t->current = t->report = t->live;
        t->downRow16 = t->live.row16; t->downCol16 = t->live.col16;
        s->ring[(t->serial - 1) % GoodixDiffRing] = t->current;
        s->rollFrames = 0; s->splitSeen = 0; s->rival = rival;
    }
    if (s->pressed && s->tune.rollover != 2 && s->rollFrames >= s->tune.hold) {
        // Rollover: the tap ends here (its key commits) and the second finger is the new press, in the same frame, so iOS gets
        // one report with the new contact down and the old one up. A finger still on the old spot becomes the ghost.
        if (low <= -GoodixDiffRelease) { s->ghost = at; s->ghostActive = 1; }
        if (s->held < GoodixDiffShort) ++s->shorts;
        at = s->rollAt; low = s->d[at] < INT16_MIN ? INT16_MIN : s->d[at];
        s->pressed = 1; started = 1; s->serial = ++s->presses; ++s->rollovers;
        s->candidate = 0; s->weak = 0; s->held = 0; s->rollFrames = 0;
        s->current.index = (uint16_t)at; s->current.value = (int16_t)low;
        goodix_diff_centroid(s, grid, at, &s->current);
    } else if (!s->pressed) {
        const unsigned seen = s->candidate;
        s->candidate = !noisy && low <= -GoodixDiffPress ? s->candidate + 1 : 0;
        s->rival = s->nodes;
        if (s->candidate) {                                 // a swipe lands moving: its speed is known when the press starts
            struct GoodixDiffPress here;
            goodix_diff_centroid(s, grid, at, &here);
            s->vr = s->candidate > 1 ? (int)here.row16 - s->candidateRow16 : 0; s->vc = s->candidate > 1 ? (int)here.col16 - s->candidateCol16 : 0;
            if (s->vr > GoodixDiffFollow * 16 || -s->vr > GoodixDiffFollow * 16 || s->vc > GoodixDiffFollow * 16 || -s->vc > GoodixDiffFollow * 16)
                s->vr = s->vc = 0;                          // another finger
            s->candidateRow16 = here.row16; s->candidateCol16 = here.col16;
            here.index = (uint16_t)at; here.value = (int16_t)low; s->landing = here;
        }
        const int lightRow = (int)(at / s->cols), lightCol = (int)(at % s->cols);
        const int32_t lightDepth = (int32_t)(s->lightFrames ? s->tune.light * 3 / 4 : s->tune.light);   // once begun, it may waver
        const int light = s->tune.light && !noisy && low <= -lightDepth;
        const int inside = lightRow > 0 && lightRow < (int)s->rows - 1 && lightCol > 1 && lightCol < (int)s->cols - 2;
        if (light && s->lightFrames && goodix_diff_apart(s, at, s->lightAt) > GoodixDiffStep) s->lightFrames = 0;
        if (!light) { s->faint += s->lightFrames != 0; s->lightFrames = 0; }
        else { s->lightUs = s->lightFrames++ ? s->lightUs + s->frameUs : 0; s->lightAt = at; }
        const int lasted = light && inside && deep <= GoodixDiffLightNodes && s->lightFrames >= GoodixDiffHold && s->frameUs &&
                           s->lightUs >= GoodixDiffLightUs;
        // A key can be up again after two slow frames. That is known only once it lifts: a finger still down after two may be the start of
        // a swipe, whose speed needs a third. On the rim two frames can be noise (gpu15 and gpu16 recorded one each, -793 and -638 deep).
        const int lr = (int)(s->landing.index / s->cols), lc = (int)(s->landing.index % s->cols);
        const int lifted = s->tune.lifted && seen >= s->tune.lifted && !s->candidate && !noisy && !lasted &&
                           lr > 0 && lr < (int)s->rows - 1 && lc > 1 && lc < (int)s->cols - 2 &&
                           s->vr < 8 && -s->vr < 8 && s->vc < 8 && -s->vc < 8;
        if (lifted) {
            s->pressed = 1; started = 1; s->serial = ++s->presses; s->lightFrames = 0; s->moving = 0; s->roaming = 0;
            s->current = s->live = s->report = s->landing; s->weak = 1;     // this frame no longer has it
            s->downRow16 = s->landing.row16; s->downCol16 = s->landing.col16;
        } else if (s->candidate >= s->tune.hold || lasted) {
            s->lights += s->candidate < s->tune.hold; s->lightFrames = 0;
            s->pressed = 1; started = 1; s->serial = ++s->presses; s->candidate = 0;
            s->current.index = (uint16_t)at; s->current.value = (int16_t)low;
            goodix_diff_centroid(s, grid, at, &s->current);
        }
    } else if (low > -GoodixDiffRelease) {
        // Debounced: a moving finger dips briefly. A tap (still inside its slop) needs fewer weak frames: iOS types a key on lift.
        if (++s->weak >= (s->moving ? s->tune.release : s->tune.tapRelease)) {
            if (s->held < GoodixDiffShort) ++s->shorts;
            s->pressed = 0; s->weak = 0;
            // A second finger already down when the tap lifted keeps the frames it has been seen for.
            if (s->rollFrames && !s->two.down) {
                s->candidate = s->rollFrames; s->rollFrames = 0; s->splitSeen = 0;
                s->candidateRow16 = (int)(s->rollAt / s->cols) * 16; s->candidateCol16 = (int)(s->rollAt % s->cols) * 16;
            }
            // The first finger lifted and the second is still down: it carries on as the only contact, same serial.
            if (s->two.down) {
                s->pressed = 1; s->serial = s->two.serial; s->weak = s->two.weak; s->held = s->two.held; s->moving = s->two.moving;
                s->current = s->two.current; s->live = s->two.live; s->report = s->two.report;
                s->downRow16 = s->two.downRow16; s->downCol16 = s->two.downCol16; s->roaming = s->two.roaming;
                s->vr = s->two.vr; s->vc = s->two.vc; s->stillUs = 0;
                at = s->live.index; low = s->live.value; s->rival = s->nodes;
                s->two.down = 0; ++s->promotions;
            }
        }
    } else if (s->weak = 0, low < s->current.value) {
        s->current.index = (uint16_t)at; s->current.value = (int16_t)low;
        goodix_diff_centroid(s, grid, at, &s->current);
    }
    int stuck = 0;
    if (s->pressed) {
        ++s->held;
        if (!s->frameUs) stuck = s->held >= GoodixDiffStuckFrames || (s->two.down && s->two.held >= GoodixDiffStuckFrames);
        else {
            // In time, and only for a press that stays where it is: a finger that moves is no baseline shift.
            const int dr = (int)s->live.row16 - (int)s->stillRow16, dc = (int)s->live.col16 - (int)s->stillCol16;
            if (started || dr > 16 || -dr > 16 || dc > 16 || -dc > 16) {
                s->stillUs = 0; s->stillRow16 = s->live.row16; s->stillCol16 = s->live.col16;
            } else s->stillUs += s->frameUs;
            stuck = s->stillUs / 1000 >= s->tune.stuckMs;
        }
    }
    if (stuck) {
        for (unsigned i = 0; i < s->nodes; ++i) s->base[i] = goodix_grid_value(grid, i);
        s->pressed = 0; s->held = 0; s->two.down = 0; s->rollFrames = 0; s->stillUs = 0; ++s->stuck;
        return started;
    }
    if (!s->pressed) s->held = 0;
    if (s->pressed && !s->weak) {                         // a weak frame keeps the last position
        const struct GoodixDiffPress was = s->live;
        s->live.index = (uint16_t)at; s->live.value = (int16_t)low;
        goodix_diff_centroid(s, grid, at, &s->live);
        if (!started) { s->vr = (int)s->live.row16 - (int)was.row16; s->vc = (int)s->live.col16 - (int)was.col16; }
        else { s->downRow16 = s->live.row16; s->downCol16 = s->live.col16; s->roaming = 0; }
        s->roaming |= goodix_diff_roams(&s->live, s->downRow16, s->downCol16);
        // A press that has moved follows its finger exactly (holding a fading swipe cut flings short by up to 200 pt).
        // Before that it is a tap: it stays put unless a firm finger leaves the slop.
        if (started) { s->report = s->live; s->moving = 0; }
        else if (!s->moving && (int32_t)s->live.value * 16 <= (int32_t)s->current.value * GoodixDiffFade16) {
            const int dr = (int)s->live.row16 - (int)s->report.row16, dc = (int)s->live.col16 - (int)s->report.col16;
            if (dr >= GoodixDiffSlop || -dr >= GoodixDiffSlop || dc >= GoodixDiffSlop || -dc >= GoodixDiffSlop) s->moving = 1;
        }
        if (s->moving) s->report = s->live;
    }
    if (s->pressed) {
        ++s->active;
        s->ring[(s->serial - 1) % GoodixDiffRing] = s->current;
    }
    // Slow drift keeps temperature/power-on settling out of the baseline; nodes under
    // the finger (within 2 of its live position, which follows a swipe) are frozen. V30
    // froze only the press's starting point, so a finger held still after moving was
    // tracked into the baseline within about a second and the touch faded out.
    const int pr = s->pressed ? (int)(s->live.index / s->cols) : -100;
    const int pc = s->pressed ? (int)(s->live.index % s->cols) : -100;
    int fingerLine = 0;
    for (unsigned i = 0; i < s->nodes; ++i) {
        int32_t d = s->d[i];
        const int r = (int)(i / s->cols), c = (int)(i % s->cols);
        // Two fingers close together on one line pull that line's running median down, so the nodes between them read high. Learned
        // as "stale baseline" (d/4 per frame, below) they became a dip of -400 that kept a press open after both had lifted. With
        // two contacts wanted, a line with a finger on it learns nothing upwards.
        if (s->tune.rollover == 2) {
            if (!c) { fingerLine = 0; for (unsigned k = 0; k < s->cols && !fingerLine; ++k) fingerLine = s->d[i + k] <= -GoodixDiffPress; }
            if (fingerLine && d > 0) continue;
        }
        if (r >= pr - 2 && r <= pr + 2 && c >= pc - 2 && c <= pc + 2) continue;
        if (s->lightFrames && s->lightUs < GoodixDiffLightKeepUs && goodix_diff_apart(s, i, s->lightAt) <= 2) continue;
        if (s->two.down && goodix_diff_apart(s, i, s->two.live.index) <= 2) continue;
        if (goodix_abs32(d) < GoodixDiffDrift && d) {
            int32_t step = d / 32;
            s->base[i] += step ? step : (d > 0 ? 1 : -1);   // integer division alone stalls below 32
        } else if (d <= -GoodixDiffRelease && !goodix_diff_supported(s, grid, i)) {
            s->base[i] += d / 8;                            // isolated dip: absorb within ~30 frames
        } else if (d >= GoodixDiffRelease) {
            s->base[i] += d / 4;                            // a finger only lowers counts: stale baseline
        } else {
            s->base[i] += d / GoodixDiffTrack;              // slow settling (|d| >= 60, so step >= 1)
        }
    }
    return started || joined;
}

// Screen position of a press in TouchState units (NativeHidInput: x 0..30480 across,
// y 0..20320 down, portrait). V26/V27 taps: the rows axis (18) is screen x from the
// left, the columns axis (40) screen y from the top; node n covers [n, n+1) of the axis.
enum { GoodixTouchStateW = 30480, GoodixTouchStateH = 20320 };
static inline void goodix_diff_screen(const struct GoodixDiffState *s, const struct GoodixDiffPress *p,
    int *x, int *y) {
    int32_t px = s->rows ? (int32_t)(((int64_t)p->row16 + 8) * GoodixTouchStateW / (s->rows * 16)) : 0;
    int32_t py = s->cols ? (int32_t)(((int64_t)p->col16 + 8) * GoodixTouchStateH / (s->cols * 16)) : 0;
    *x = px < 0 ? 0 : px >= GoodixTouchStateW ? GoodixTouchStateW - 1 : px;
    *y = py < 0 ? 0 : py >= GoodixTouchStateH ? GoodixTouchStateH - 1 : py;
}
