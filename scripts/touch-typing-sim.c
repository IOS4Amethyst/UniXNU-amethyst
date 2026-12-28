// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host simulation of fast typing through the real detector (package/touch/GoodixBerlinDiff.h) and publisher (GoodixContacts.h), run by
// scripts/test-touch-typing.py. Finger shapes, landing and lifting times follow the taps recorded on the phone (centre -900..-1400, half
// of it one node away, a thumb up to 3 x 5 nodes; full depth within about 12 ms, gone within about 25 ms). Two thumbs type a text on the
// keyboard's key positions (1.8 x 2.3 nodes apart), the next one often landing before or just as the last one lifts.
// Every contact is matched with the tap it came from: lost taps, keys merged into one moving contact, double taps, delays.
// Then one finger swipes, turns round, slides over keys and holds, and two pinch: that must stay one (two) contacts.
// "-v" prints every table row; the tables of the old rule (tune.split = 0) are for comparison.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include "GoodixBerlinDiff.h"
#include "GoodixContacts.h"

enum { R = 18, C = 40, Base = 10640, MaxTaps = 500, MaxContacts = 1000 };
static int failures, verbose;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL line %d %s: ", __LINE__, #c); printf(__VA_ARGS__); puts(""); ++failures; } } while (0)

static uint64_t seed;
static double uniform(void) { seed ^= seed << 13; seed ^= seed >> 7; seed ^= seed << 17; return (double)(seed >> 11) / 9007199254740992.0; }
static double normal(void) { double a = -6; for (int i = 0; i < 12; ++i) a += uniform(); return a; }

static uint8_t grid[2 * R * C];
static double field[R * C];
static struct GoodixDiffState s;
static struct GoodixContacts contacts;
static struct GoodixContactReport report;
static double now;

static void finger(double row, double col, double depth, double wr, double wc) {
    for (int r = (int)row - 5; r <= (int)row + 6; ++r)
        for (int c = (int)col - 5; c <= (int)col + 6; ++c) {
            if (r < 0 || r >= R || c < 0 || c >= C) continue;
            const double a = (r - row) / wr, b = (c - col) / wc;
            field[r * C + c] -= depth * exp(-pow(a * a + b * b, 1.25));
        }
}
static void frame(double fps) {
    const double period = 1000 / fps * (1 + .1 * (uniform() - .5));
    for (int r = 0; r < R; ++r) {
        const double line = 60 * normal();
        for (int c = 0; c < C; ++c) {
            const int i = r * C + c, v = (int)(Base + field[i] + line + 28 * (uniform() + uniform() + uniform() - 1.5));
            grid[2 * i] = (uint8_t)v; grid[2 * i + 1] = (uint8_t)(v >> 8);
        }
    }
    s.frameUs = (uint32_t)(period * 1000); goodix_diff_pace(&s);
    goodix_diff_frame(&s, grid);
    goodix_contacts_report(&contacts, &s, &report);
    memset(field, 0, sizeof field);
    now += period;
}
static void start(unsigned split) {
    goodix_diff_reset(&s, R, C); s.tune.rollover = 2; s.tune.split = split;
    goodix_contacts_reset(&contacts, 8);
    memset(field, 0, sizeof field); now = 0;
    for (int f = 0; f < GoodixDiffLearnFrames + 5; ++f) frame(158);
    now = 0;
}

struct Tap { double on, off, row, col, depth, wr, wc; int hits; };
struct Contact { int id, open; double down, up, row, col, move; };
struct Result { unsigned taps, overlaps, lost, merged, twice, extra; double down, up; };
static const char *const text = "the quick brown fox jumps over the lazy dog and then we should go to the store for some more bread before they close "
    "tonight because there is nothing left at home what do you think about that i will be there in about ten minutes please wait for me";

static int byValue(const void *a, const void *b) { const double x = *(const double *)a - *(const double *)b; return x < 0 ? -1 : x > 0; }
static struct Result type(unsigned split, double fps, double rate, double dwell, uint64_t with) {
    static struct Tap taps[MaxTaps]; static struct Contact cs[MaxContacts];
    static const char *const rows[3] = {"qwertyuiop", "asdfghjkl", "zxcvbnm"}; static const double indent[3] = {.5, 1, 2};
    unsigned n = 0, m = 0, first = 0; struct Result out; memset(&out, 0, sizeof out);
    seed = 88172645463325252ull + with * 1000003;
    start(split);
    double t = 200, busy[2] = {0, 0};
    for (const char *p = text; *p && n < MaxTaps; ++p) {
        struct Tap *k = &taps[n++]; memset(k, 0, sizeof *k);
        k->row = uniform() < .5 ? 7.5 : 10.5; k->col = 35.9;                    // the space bar, by either thumb
        for (int r = 0; r < 3; ++r) { const char *q = strchr(rows[r], *p); if (q) { k->row = (double)(q - rows[r] + indent[r]) * 1.8; k->col = 29 + 2.3 * r; } }
        const int thumb = k->row > 8.9;
        t += 1000 / rate * (1 + .25 * normal());
        if (t < busy[thumb] + 45) t = busy[thumb] + 45;                         // the same thumb has to lift and travel
        const double d = dwell * (1 + .2 * normal());
        k->on = t; k->off = busy[thumb] = t + (d < 35 ? 35 : d);
        k->row += .15 * normal(); k->col += .15 * normal();
        k->depth = 900 + 450 * uniform(); k->wr = 1.15 + .45 * uniform(); k->wc = 1.15 + .6 * uniform();
        if (n > 1) out.overlaps += k->on < taps[n - 2].off;
    }
    const double end = taps[n - 1].off + 200;
    while (now < end) {
        while (first < n && taps[first].off + 60 < now) ++first;
        for (unsigned k = first; k < n && taps[k].on - 20 < now; ++k) {
            const struct Tap *a = &taps[k];
            double part = now < a->on ? 1 + (now - a->on) / 12 : now > a->off ? 1 - (now - a->off) / 25 : 1;
            if (part > 0) finger(a->row, a->col, a->depth * part, a->wr, a->wc);
        }
        const double at = now;
        frame(fps);
        int seen[2] = {0, 0};
        for (unsigned j = m > 12 ? m - 12 : 0; j < m; ++j) {
            if (!cs[j].open) continue;
            unsigned k = 0; while (k < report.count && report.id[k] != cs[j].id) ++k;
            if (k == report.count) { cs[j].open = 0; cs[j].up = at; continue; }
            const double move = fmax(fabs(report.at[k].row16 / 16. - cs[j].row), fabs(report.at[k].col16 / 16. - cs[j].col));
            seen[k] = 1; if (move > cs[j].move) cs[j].move = move;
        }
        for (unsigned k = 0; k < report.count; ++k)
            if (!seen[k] && m < MaxContacts) cs[m++] = (struct Contact){report.id[k], 1, at, 0, report.at[k].row16 / 16., report.at[k].col16 / 16., 0};
    }
    static double downs[MaxContacts], ups[MaxContacts]; unsigned d = 0;
    for (unsigned j = 0; j < m; ++j) {
        int best = -1; double close = 1.3;
        for (unsigned k = 0; k < n; ++k) {
            const double off = hypot(cs[j].row - taps[k].row, cs[j].col - taps[k].col);
            if (cs[j].down >= taps[k].on - 15 && cs[j].down <= taps[k].off + 40 && off < close) { close = off; best = (int)k; }
        }
        if (best < 0) { ++out.extra; continue; }
        if (taps[best].hits++) ++out.twice; else { downs[d] = cs[j].down - taps[best].on; ups[d++] = cs[j].up - taps[best].off; }
        out.merged += cs[j].move > 1.2;
    }
    for (unsigned k = 0; k < n; ++k) out.lost += !taps[k].hits;
    qsort(downs, d, sizeof *downs, byValue); qsort(ups, d, sizeof *ups, byValue);
    out.taps = n; out.down = downs[d / 2]; out.up = ups[d / 2];
    return out;
}

// One finger along a path: speed in nodes per ms (1 m/s is 0.26), `ramp` ms to get there, turning round after `turn` ms.
static unsigned swipe(double fps, double row, double col, double speed, double ramp, double turn, double ms) {
    start(1);
    const unsigned before = contacts.stats.downs;
    double at = 0;
    while (now < ms + 100) {
        const double was = now;
        if (now < ms) finger(row, col + at, 1150, 1.3, 1.5);
        frame(fps);
        double v = ramp > 0 && was < ramp ? speed * was / ramp : speed;
        if (turn > 0 && was > turn) v = was < turn + 2 * ramp ? speed * (1 - (was - turn) / ramp) : -speed;
        at += v * (now - was);
    }
    return contacts.stats.downs - before;
}

int main(int argc, char **argv) {
    verbose = argc > 1 && !strcmp(argv[1], "-v");
    static const double fps[3] = {95, 158, 240};
    double worst = 0; unsigned oldMerged = 0, newMerged = 0, oldLost = 0, newLost = 0, taps = 0;
    for (int f = 0; f < 3; ++f)
        for (int rate = 8; rate <= 12; rate += 4)
            for (int dwell = 50; dwell <= 110; dwell += 30)
                for (unsigned split = 0; split <= 1; ++split) {
                    struct Result sum; memset(&sum, 0, sizeof sum);
                    for (unsigned with = 1; with <= 1; ++with) {
                        const struct Result one = type(split, fps[f], rate, dwell, with);
                        sum.taps += one.taps; sum.overlaps += one.overlaps; sum.lost += one.lost; sum.merged += one.merged;
                        sum.twice += one.twice; sum.extra += one.extra; sum.down += one.down; sum.up += one.up;
                    }
                    if (verbose) printf("%s %3.0f fps %2d taps/s %3d ms: overlap %3u lost %3u merged %3u twice %u extra %u of %u, down %.0f up %.0f ms\n",
                        split ? "new" : "old", fps[f], rate, dwell, sum.overlaps, sum.lost, sum.merged, sum.twice, sum.extra, sum.taps, sum.down, sum.up);
                    if (!split) { oldMerged += sum.merged; oldLost += sum.lost; continue; }
                    newMerged += sum.merged; newLost += sum.lost; taps += sum.taps;
                    worst = fmax(worst, (double)sum.merged / sum.taps);
                    CHECK(sum.merged * 50 <= sum.taps && sum.lost * 40 <= sum.taps, "%.0f fps, %d taps/s, %d ms: %u merged, %u lost of %u",
                        fps[f], rate, dwell, sum.merged, sum.lost, sum.taps);
                    CHECK(sum.twice * 200 <= sum.taps && sum.extra * 200 <= sum.taps, "%.0f fps: %u twice, %u extra", fps[f], sum.twice, sum.extra);
                    CHECK(sum.down < 3.2 * 1000 / fps[f] + 3 && sum.up < 2.2 * 1000 / fps[f] + 20, "%.0f fps: down %.1f up %.1f ms", fps[f], sum.down, sum.up);
                }
    CHECK(newMerged * 4 < oldMerged, "%u merged against %u before", newMerged, oldMerged);

    for (int f = 0; f < 3; ++f) {
        for (int k = 1; k <= 6; ++k) {
            const double speed = .13 * k;                                       // 0.5 to 3 m/s
            const double length = 28 / speed;
            CHECK(swipe(fps[f], 9, 4, speed, 25, 0, length) == 1, "%.0f fps: swipe %.1f m/s from rest", fps[f], speed / .26);
            CHECK(swipe(fps[f], 9, 4, speed, 0, 0, length) == 1, "%.0f fps: swipe %.1f m/s landing at full speed", fps[f], speed / .26);
        }
        CHECK(swipe(fps[f], 9, 6, .4, 20, 60, 120) == 1, "%.0f fps: swipe that turns round", fps[f]);
        CHECK(swipe(fps[f], 9, 10, .05, 40, 300, 600) == 1, "%.0f fps: slow drag back and forth", fps[f]);
        // Slide typing on purpose: from key to key with stops, one contact that moves all the way.
        start(1);
        static const double path[5][2] = {{8.1, 29}, {10.8, 31.3}, {4.5, 29}, {2.7, 33.6}, {15.3, 29}};
        double row = 0, col = 0;
        while (now < 1200) {
            const int leg = (int)(now / 240) < 4 ? (int)(now / 240) : 3;
            double part = (now - leg * 240 - 60) / 180; part = part < 0 ? 0 : part > 1 ? 1 : part;
            part = part * part * (3 - 2 * part);
            row = path[leg][0] + (path[leg + 1][0] - path[leg][0]) * part; col = path[leg][1] + (path[leg + 1][1] - path[leg][1]) * part;
            finger(row, col, 1150, 1.3, 1.5); frame(fps[f]);
        }
        CHECK(contacts.stats.downs == 1 && report.count == 1 && fabs(report.at[0].row16 / 16. - row) < .5, "%.0f fps: slide typing, %u contacts",
            fps[f], contacts.stats.downs);
        // Two fingers land together and pinch open quickly from rest, then close.
        start(1);
        double gap = 5;
        while (now < 700) {
            const double was = now;
            finger(9, 20 - gap / 2, 1100, 1.2, 1.2); finger(9, 20 + gap / 2, 1200, 1.2, 1.2); frame(fps[f]);
            const double v = was < 80 ? 0 : was < 350 ? .08 * fmin(1, (was - 80) / 30) : was < 380 ? 0 : -.07;
            gap = fmax(5, gap + v * (now - was));
        }
        CHECK(contacts.stats.downs == 2 && report.count == 2, "%.0f fps: pinch, %u contacts", fps[f], contacts.stats.downs);
        // Light taps (700 here is about 500 after the line filter): nearly every one counts, and once, unless it is fainter still, on the rim, or the rule is off.
        static const struct {double depth, col; unsigned light, downs;} kLight[] = {{700, 36, GoodixDiffLight, 40}, {700, 36, 0, 5}, {400, 36, GoodixDiffLight, 0}, {560, 0, GoodixDiffLight, 0}};
        for (unsigned k = 0; k < sizeof kLight / sizeof *kLight; ++k) {
            start(1); s.tune.light = kLight[k].light;
            while (now < 40 * 200) {
                const double at = fmod(now, 200), up = at < 10 ? at / 10 : at < 65 ? 1 : at < 85 ? (85 - at) / 20 : 0;
                if (up > 0) finger(9, kLight[k].col, kLight[k].depth * up, 1.3, 1.5);
                frame(fps[f]);
            }
            CHECK(contacts.stats.downs + 5 >= kLight[k].downs && contacts.stats.downs <= kLight[k].downs, "%.0f fps: 40 taps %.0f deep at column %.0f, rule %u: %u contacts",
                fps[f], kLight[k].depth, kLight[k].col, kLight[k].light, contacts.stats.downs);
        }
        // A long press is not cut off after 600 frames (3.8 s at 158 fps); one that never moves for stuckMs is a baseline shift.
        start(1);
        while (now < 9000) { finger(9, 20, 1200, 1.3, 1.5); frame(fps[f]); }
        CHECK(contacts.stats.downs == 1 && report.count == 1 && !s.stuck, "%.0f fps: held 9 s", fps[f]);
        while (now < 10500) { finger(9, 20, 1200, 1.3, 1.5); frame(fps[f]); }
        CHECK(s.stuck == 1 && !report.count, "%.0f fps: held 10.5 s", fps[f]);
    }
    if (failures) return 1;
    printf("PASS: Goodix typing simulation: %u taps at 95, 158 and 240 fps, 8 to 12 a second: keys merged into a slide %u -> %u, lost %u -> %u "
           "(worst case %.1f %% merged); swipes, turns, slide typing, pinch and a 9 s hold stay whole\n", taps, oldMerged, newMerged, oldLost, newLost, 100 * worst);
    return 0;
}
