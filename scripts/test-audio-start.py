#!/usr/bin/env python3
"""Host test of playback starts: the real beginRun() and fill() of AmethystAudioProbe.cpp and the real NativeIOA2 clock, with a model of the DSP (a
period every 10 ms, four on the way) and of iOS. iOS's clock is HALS_IOClock::Update of 24A446 step by step: 24 MHz until it has stamps, the mean of
the last 12 intervals with that guess as the first, counted from the stamp before the last; a stamp it missed starts it anew. Its IO loop writes a
block when its clock comes within AHEAD + block of it and skips forward when it is late; with the former start this model gives the gaps the
phone's log showed (kaud137 [audio-starts]). iOS's sound is a counter, so the test sees every frame lost, repeated or silent.
The exact clock (/chosen amethyst-timebase-hz=24000000) runs the same with a 24 MHz timebase, no quick start and iOS's check that a stamp from
the fifth on is not over 48000 ticks early: nothing may be missing and iOS's clock may never be off.
--old prints the former start (the curve, 4640 frames behind)."""
import subprocess, sys, tempfile
from pathlib import Path
# --nowait: without the reader's wait for a stream that joins
root = Path(__file__).resolve().parents[1]
text = (root / 'package/audio/AmethystAudioProbe.cpp').read_text()
def body(head):
    at = text.index(head); return text[at:text.index('\n}\n', at) + 3]
marks = '\n'.join(l for l in text.split('\n') if l.startswith(('constexpr int16_t kReadLeft', 'constexpr uint32_t kEarlyFrames', 'constexpr uint32_t kExactLag', 'constexpr uint32_t kLateFrames', 'constexpr int64_t kJumpTo', 'constexpr int64_t kEarly', 'int16_t gEarly')))
if '--nowait' in sys.argv: marks = marks.replace('kLateFrames = 2720', 'kLateFrames = 0')
MAIN = r'''
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <vector>
#include "NativeIOA2Core.h"
constexpr uint32_t kPeriodFrames = 480, kChannels = 2;
@MARKS@
struct Shared {uint32_t speaker_running, speaker_volume, output_epoch; uint64_t speaker_anchor_host; int16_t *speaker_ring;};
using NativeIOA2SharedStateT = Shared;
#define NativeIOA2SharedState NativeIOA2SharedStateT
struct {bool guardOff, tone, wrote, begun, early, exact; int64_t earlyFrom, earlyTo; uint32_t toneAtten, toneAt, atten, mode, lag, late, unwritten, epoch, inFlight; uint64_t first, base, next, done, doneTicks; Shared *ioa2; struct {uint32_t cut;} guard; int limiter;} gAudio;
int16_t kSine[64]; volatile int32_t amethyst_audio_ioa2[16], amethyst_audio_gaps[35]; uint64_t gNow, kMs = 19200;   // ticks; 24000 a millisecond with the exact clock
void soften(int16_t *, const uint8_t *, uint32_t, bool) {}   // the fades: test-audio-gaps.py
uint32_t guard_gain(uint32_t q, uint32_t) {return q;} void limiter_run(int *, int16_t *, uint32_t) {}
uint32_t unity(uint32_t) {return 32768;}
#define native_ioa2_volume_q15 unity
uint64_t nowMs() {return gNow / kMs;} uint64_t mach_absolute_time() {return gNow;}
void absolutetime_to_nanoseconds(uint64_t t, uint64_t *ns) {*ns = t * 1000000 / kMs;}
@BEGIN@
@FILL@
constexpr uint32_t R = NATIVE_IOA2_RING_FRAMES, kAhead = 144 + 454;
struct Hal {
    bool strict = false; int resets = 0;
    unsigned n = 0; double S[3], h[3], aS = 0, ah = 0, rate = 500; std::vector<double> w;
    void stamp(uint64_t s, uint64_t t) {
        if (n && (double)s == S[2]) return;
        if (!n || (double)s != S[2] + R || (strict && n >= 4 && (double)t < h[2] + rate * R - 48000)) {resets += n != 0; S[2] = s; h[2] = t; S[1] = S[2] - R; h[1] = h[2] - 500. * R; S[0] = S[1] - R; h[0] = h[1] - 500. * R; w.clear(); n = 1; rate = 500;}
        else {S[0] = S[1]; h[0] = h[1]; S[1] = S[2]; h[1] = h[2]; S[2] = s; h[2] = t; ++n; w.push_back((h[1] - h[0]) / R); if (w.size() > 12) w.erase(w.begin());
            rate = 0; for (double x : w) rate += x; rate /= w.size();}
        aS = S[1]; ah = h[1];
    }
    double now() const {return aS + ((double)gNow - ah) / rate;}
};
static int16_t ring[R * 2], out[960];
struct Result {int gaps, silent, lost, first, skips, back, jumpMs, lead, begin, off, resets;};
enum {Old, Quick, Exact};
Result run(int mode, uint32_t coldMs, uint32_t warmMs, uint32_t block, uint32_t secs, uint32_t joinMs = 0) {
    const bool old = mode == Old, exact = mode == Exact; kMs = exact ? 24000 : 19200; const double perFrame = kMs / 48.;
    Shared s{}; s.speaker_ring = ring; s.speaker_volume = 100;
    memset((void *)&gAudio, 0, sizeof gAudio); memset((void *)amethyst_audio_gaps, 0, sizeof amethyst_audio_gaps);
    gAudio.ioa2 = &s; gAudio.lag = old ? 4640 : exact ? kExactLag : 32; gAudio.exact = exact; gNow = 100000ull * kMs;
    NativeIOA2Config cfg{}, c{}; native_ioa2_config_init_defaults(&cfg); if (!exact) {native_ioa2_config_set_slew_19_2mhz(&cfg); cfg.speaker_quick_start = !old;}
    native_ioa2_config_normalize(&cfg, &c);
    NativeIOA2Slew slew{}; if (c.speaker_quick_start) slew.quick = 1; else if (c.enable_zts_slew) {slew.enabled = 1; for (int i = 0; i < 3; ++i) slew.cum_extra[i] = c.zts_slew_cum_extra[i];}
    NativeIOA2Timebase tb{uint32_t(perFrame), 1}; NativeIOA2ClockState clock{};
    Hal hal; uint64_t stampS = 0, stampH = 0, next = 0; Result r{}; uint32_t sound = 0; bool begun = false; double seen = 0; uint64_t startAt = 0; int lastSound = -1, quiet = 0;
    const uint32_t mark = (uint32_t)(uint16_t)kReadLeft | (uint32_t)(uint16_t)kReadRight << 16;
    auto startIO = [&] {
        startAt = gNow; const uint64_t now = gNow - (mode != Quick ? 0 : native_ioa2_frames_to_ticks(NATIVE_IOA2_QUICK_PAST, &tb));
        for (uint32_t i = 0; i < R; ++i) memcpy(ring + 2 * i, &mark, 4); 
        if (old) memset(ring, 0, sizeof ring);
        native_ioa2_clock_reset(&clock, now); stampS = 0; stampH = now; hal = Hal{}; hal.strict = exact; begun = false; sound = 0; lastSound = -1; quiet = 0; r = Result{}; r.first = -1;
        s.speaker_anchor_host = now; s.speaker_running = 1; s.output_epoch++;};
    auto ios = [&] {   // one block per wake
        for (;;) {
            if (!begun) {hal.stamp(stampS, stampH); next = (uint64_t)hal.now() + block + kAhead; begun = true; seen = 0;}
            if (hal.now() < (double)next - block - kAhead) return;
            hal.stamp(stampS, stampH);
            const double t = hal.now(); if (t < seen - 1) r.back = std::max(r.back, (int)(seen - t)); seen = t; r.resets = hal.resets; if (exact) r.off = std::max(r.off, (int)std::abs(t - (double)(gNow - startAt) / perFrame));
            if (t > (double)next - 144) {const uint64_t to = (uint64_t)t + block + kAhead; ++r.skips; r.jumpMs = (int)((gNow - startAt) / kMs); next = to;}
            for (uint32_t i = 0; i < block; ++i) {const uint32_t at = (uint32_t)((next + i) % R) * 2; ring[at] = (int16_t)(sound % 30000); ring[at + 1] = (int16_t)(1 + sound / 30000); ++sound;}
            next += block;
        }};
    auto hear = [&] {for (uint32_t i = 0; i < kPeriodFrames; ++i) {
        if (!out[2 * i + 1]) {++quiet; continue;}
        const int f = out[2 * i] + (out[2 * i + 1] - 1) * 30000;
        if (lastSound < 0) {r.first = (int)((gNow - startAt) / kMs) + 40; r.begin = f;}
        else {if (quiet) {++r.gaps; r.silent += quiet;} if (f != lastSound + 1) r.lost += std::abs(f - lastSound - 1);}
        lastSound = f; quiet = 0;}};
    auto submit = [&] {while (gAudio.inFlight < 4) {fill(out, gAudio.next++); hear(); gAudio.inFlight++;}};
    auto tick = [&] {uint64_t st = 0, ht = 0; if (native_ioa2_clock_quick(&clock, &tb, &slew, gNow, &st, &ht) || native_ioa2_clock_tick(&clock, &tb, &slew, gNow, &st, &ht)) {stampS = st; stampH = ht;}};
    startIO();
    for (uint32_t i = 0; i < coldMs; ++i) {gNow += kMs; if (i % 5 == 4) tick(); ios();}
    beginRun(); submit();
    for (uint32_t t = 1; t < warmMs + secs * 1000; ++t) {
        gNow += kMs;
        if (t == warmMs) startIO();
        if (s.output_epoch != gAudio.epoch) beginRun();
        if (joinMs && t == warmMs + joinMs) {hal = Hal{}; hal.strict = exact; begun = false; sound = 0; lastSound = -1; quiet = 0; r.gaps = r.silent = r.lost = r.skips = 0;}   // a second stream takes over
        if (t % 5 == 0) tick();
        ios();
        if (t % 10) continue;
        gAudio.inFlight--; gAudio.done++; gAudio.doneTicks = gNow;
        uint64_t st = 0, ht = 0;
        if (gAudio.done > gAudio.first && native_ioa2_clock_on_dma(&clock, &slew, gAudio.base + (gAudio.done - gAudio.first) * 480, gNow, &st, &ht)) {stampS = st; stampH = ht;}
        submit();
    }
    r.lead = amethyst_audio_gaps[4];
    return r;
}
int main(int argc, char **argv) {
    const int which = argc > 1 ? atoi(argv[1]) : Quick; int bad = 0; const char *names[] = {"old", "new", "exact"};
    for (uint32_t block : {256u, 512u, 1024u, 2048u}) {
        Result w{}; w.lead = 99999; int n = 0;
        auto add = [&](const Result &r) {++n; w.gaps = std::max(w.gaps, r.gaps); w.silent = std::max(w.silent, r.silent); w.lost = std::max(w.lost, r.lost); w.first = std::max(w.first, r.first);
            w.skips = std::max(w.skips, r.skips); w.back = std::max(w.back, r.back); w.jumpMs = std::max(w.jumpMs, r.jumpMs); w.lead = std::min(w.lead, r.lead); w.off = std::max(w.off, r.off); w.resets = std::max(w.resets, r.resets);};
        for (uint32_t cold = 20; cold <= 120; cold += 5) add(run(which, cold, 99999999, block, 0) );
        for (uint32_t warm = 1500; warm < 1520; warm += 1) add(run(which, 60, warm, block, 4));
        printf("%s start, blocks of %4u: worst of %d: %d gaps, %d frames silent, %d lost later, first sound after %d ms, %d skips (last %d ms after the start), back %d, least lead %d, clock off by %d, %d resets\n",
            names[which], block, n, w.gaps, w.silent, w.lost, w.first, w.skips, w.jumpMs, w.back, w.lead, w.off, w.resets);
        if (w.gaps > (block > 1024 ? 4 : 1) || (block <= 1024 && (w.silent > 480 || w.lost > 480)) || w.skips > 1) ++bad;
        if (which == Exact && (w.gaps || w.silent || w.lost || w.skips || w.off > 2 || w.resets || w.lead < 200)) ++bad;   // one join, at iOS's jump
    }
    for (uint32_t block : {256u, 512u, 1024u, 1156u}) {   // a stream joins the running speaker: iOS's clock is wrong again, but its gaps must stay few
        int gaps = 0, silent = 0, n = 0, all = 0;
        for (uint32_t at = 1000; at < 1172; at += 9) {const Result r = run(which, 60, 1500, block, 4, at); ++n; all += r.gaps; gaps = std::max(gaps, r.gaps); silent = std::max(silent, r.silent);}
        printf("joining stream, blocks of %4u: worst of %d: %d gaps (%.1f on average), %d frames silent\n", block, n, gaps, (double)all / n, silent);
        if (kLateFrames && (which == Exact ? gaps > 1 || silent > 64 : gaps > (block < 1024 ? 7 : 3))) ++bad;   // exact: the seam between the two
    }
    return bad != 0;
}
'''
MAIN = MAIN.replace("add(run(which, cold, 99999999, block, 0) );", "add(run(which, cold, 5000, block, 0));")
with tempfile.TemporaryDirectory() as d:
    d = Path(d); (d / 'm.cpp').write_text(MAIN.replace('@MARKS@', marks).replace('@BEGIN@', body('void beginRun() {')).replace('@FILL@', body('void fill(int16_t *dst, uint64_t n) {')))
    core = root / 'drivers/NativeIOA2Audio'
    inc = ['-I', str(core / 'include'), '-I', str(core / 'src')]
    subprocess.run(['gcc', '-O2', '-c', *inc, str(core / 'src/NativeIOA2Core.c'), '-o', str(d / 'c.o')], check=True)
    subprocess.run(['g++', '-std=c++17', '-O2', '-Wall', *inc, str(d / 'm.cpp'), str(d / 'c.o'), '-o', str(d / 't')], check=True)
    if '--old' in sys.argv: subprocess.run([str(d / 't'), '0'])
    subprocess.run([str(d / 't')], check=True)
    subprocess.run([str(d / 't'), '2'], check=True)
print('PASS')
