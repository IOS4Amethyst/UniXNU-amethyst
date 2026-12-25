/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host checks for AmethystGuard.c: every action only lowers the output. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "AmethystGuard.h"
static int failures;
#define CHECK(c) do {if (!(c)) {fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); failures++;}} while (0)

static void test_status(void)
{
    Guard g = {0};
    uint64_t t = 1000;
    /* the state both parts report on the phone never acts */
    for (int i = 0; i < 1000; ++i, t += 500) {CHECK(guard_status(&g, i & 1, 0x0042, t) == GuardKeep); guard_tick(&g, t); CHECK(!guard_blocked(&g, t));}
    CHECK(!g.cut && !g.trips && !g.soft && !g.seen);
    /* one odd read does nothing */
    CHECK(guard_status(&g, 0, 0x0042 | GUARD_FS_OC, t) == GuardKeep && guard_status(&g, 0, 0x0042, t + 500) == GuardKeep);
    CHECK(guard_status(&g, 0, GUARD_FS_OC, t + 1000) == GuardKeep && guard_status(&g, 1, GUARD_FS_OC, t + 1000) == GuardKeep);
    CHECK(guard_status(&g, 0, 0x0042, t + 1500) == GuardKeep && guard_status(&g, 1, 0x0042, t + 1500) == GuardKeep && !g.cut);
    CHECK(g.seen == (GUARD_FS_OC | GUARD_FS_OC << 16));
    /* a lasting warning: 6 dB per two reads up to the limit, then slowly back after the hold time */
    t += 2000;
    for (int i = 0; i < 20; ++i, t += 500) guard_status(&g, 1, 0x0042 | GUARD_FS_OTW, t);
    CHECK(g.cut == GUARD_CUT_MAX && !g.trips);
    const uint64_t last = t - 500;
    guard_tick(&g, last + GUARD_HOLD_MS - 1);
    CHECK(g.cut == GUARD_CUT_MAX);
    for (t = last + GUARD_HOLD_MS; g.cut; t += 100) guard_tick(&g, t);
    CHECK(t - last >= GUARD_HOLD_MS + (GUARD_CUT_MAX - 1) * 1000);
    /* hard faults: off, back after the pause with a cut, and off for good at the third */
    for (unsigned n = 1; n <= GUARD_TRIPS; ++n) {
        CHECK(guard_status(&g, 0, GUARD_FS_OTP, t) == GuardKeep);
        CHECK(guard_status(&g, 0, GUARD_FS_OTP, t + 500) == GuardPowerOff);
        CHECK(guard_blocked(&g, t + 501) && g.trips == n && g.cut >= 12);
        CHECK(guard_status(&g, 0, GUARD_FS_OTP, t + 1000) == GuardKeep);
        guard_status(&g, 0, 0x0042, t + 1500);
        t += 500 + GUARD_OFF_MS;
        CHECK(guard_blocked(&g, t) == (n == GUARD_TRIPS));
    }
    CHECK(guard_blocked(&g, t + 1000000000ull));
    CHECK(guard_status(&g, 7, 0xffff, t) == GuardKeep);
    for (uint32_t q = 0; q <= 32768; q += 97) for (uint32_t c = 0; c < 100; ++c) CHECK(guard_gain(q, c) <= q && (!c || guard_gain(q, c) <= guard_gain(q, c - 1)));
    CHECK(guard_gain(32768, 0) == 32768 && guard_gain(32768, 12) == 8192);
}

static void test_unread(void)
{
    /* one missed read does nothing; a silent part costs one step, once, and the cut stays while it is silent */
    Guard g = {0};
    uint64_t t = 1000;
    CHECK(guard_unread(&g, 0, t) == GuardKeep && !g.cut);
    guard_status(&g, 0, 0x0042, t += 500);
    CHECK(guard_unread(&g, 0, t += 500) == GuardKeep && !g.cut);
    for (int i = 0; i < 300; ++i) {guard_tick(&g, t += 10000); CHECK(guard_unread(&g, 0, t) == GuardKeep); CHECK(i < 1 || g.cut == GUARD_CUT_STEP);}
    CHECK(g.cut == GUARD_CUT_STEP && !g.trips);
    CHECK(g.cut == GUARD_CUT_STEP);
    guard_status(&g, 0, 0x0042, t);
    for (int i = 0; i < 40; ++i) guard_tick(&g, t += 1000);
    CHECK(!g.cut);
    /* silent right after a hard fault: off, with the usual pause */
    Guard h = {0};
    CHECK(guard_status(&h, 1, GUARD_FS_OTP, 1000) == GuardKeep && guard_unread(&h, 1, 1500) == GuardKeep);
    CHECK(guard_unread(&h, 1, 2000) == GuardPowerOff && h.trips == 1 && guard_blocked(&h, 2001) && h.cut >= 12);
    CHECK(guard_unread(&h, 7, 2000) == GuardKeep);
}

static double run(Limiter *l, double hz, double amplitude, unsigned periods, int *over)
{
    static double phase;
    double rms = 0;
    for (unsigned p = 0; p < periods; ++p) {
        int16_t b[960];
        int top = 0, out = 0;
        rms = 0;
        for (int i = 0; i < 480; ++i) {
            b[2 * i] = b[2 * i + 1] = (int16_t)lrint(amplitude * sin(phase));
            phase += 2 * M_PI * hz / 48000;
            if (abs(b[2 * i]) > top) top = abs(b[2 * i]);
        }
        limiter_run(l, b, 480);
        for (int i = 0; i < 960; ++i) {if (abs(b[i]) > out) out = abs(b[i]); rms += (double)b[i] * b[i] / 960;}
        if (out > top) ++*over;
    }
    return sqrt(rms);
}
static void test_limiter(void)
{
    int over = 0;
    Limiter l = {0};
    /* quiet sound passes with its level */
    double r = run(&l, 1000, 3000, 500, &over);
    CHECK(fabs(20 * log10(r / (3000 / sqrt(2)))) < 0.2 && l.gain == 32768);
    /* a lasting tone at the loudest level the 6 dB cut lets through comes down to the limit */
    r = run(&l, 1000, 16383, 3000, &over);
    const double limit = sqrt((double)LIMIT_MEAN);
    CHECK(r < limit * 1.06 && r > limit * 0.85);
    CHECK(l.low < 32768);
    /* and recovers, never above unity */
    run(&l, 1000, 1000, 6000, &over);
    CHECK(l.gain == 32768);
    /* bass is cut: 20 Hz at least 12 dB down */
    Limiter b = {0};
    r = run(&b, 20, 8000, 300, &over);
    CHECK(r < 8000 / sqrt(2) / 4);
    /* noise, full-scale squares and DC never exceed the period's input peak */
    Limiter n = {0};
    unsigned seed = 1;
    for (int p = 0; p < 4000; ++p) {
        int16_t s[960];
        int top = 0, out = 0;
        for (int i = 0; i < 960; ++i) {
            seed = seed * 1103515245u + 12345u;
            s[i] = p % 3 == 0 ? (int16_t)(seed >> 16) : p % 3 == 1 ? (int16_t)((i / 100) & 1 ? 32767 : -32768) : (int16_t)-32768;
            if (abs(s[i]) > top) top = abs(s[i]);
        }
        limiter_run(&n, s, 480);
        for (int i = 0; i < 960; ++i) if (abs(s[i]) > out) out = abs(s[i]);
        if (out > top) ++over;
    }
    CHECK(!over);
    int16_t silence[960] = {0};
    for (int p = 0; p < 200; ++p) {memset(silence, 0, sizeof silence); limiter_run(&n, silence, 480);}
    for (int i = 0; i < 960; ++i) CHECK(silence[i] == 0);
    limiter_run(&n, silence, 0);
}
int main(void)
{
    test_status(); test_unread();
    test_limiter();
    if (!failures) puts("PASS: speaker guard (faults only lower the output) and limiter");
    return failures ? 1 : 0;
}
