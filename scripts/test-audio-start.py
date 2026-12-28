#!/usr/bin/env python3
"""Host test of playback starts: the real beginRun() and fill() of AmethystAudioProbe.cpp and the real NativeIOA2 clock, with a model of the DSP
(a period every 10 ms, four on the way) and of iOS (writes blocks ahead of the time the clock reports, and takes 500 ticks for a frame until the first report: that is what the clock's start-up slew is for). Every start, from cold after 20..300 ms or
on a path still up, must play without a gap once iOS's frames begin, and iOS's time must never move back. --old runs the former start, which must fail."""
import subprocess, sys, tempfile
from pathlib import Path
root = Path(__file__).resolve().parents[1]
text = (root / 'package/audio/AmethystAudioProbe.cpp').read_text()
def body(head):
    at = text.index(head); return text[at:text.index('\n}\n', at) + 3]
marks = next(l for l in text.split('\n') if l.startswith('constexpr int16_t kReadLeft'))
MAIN = r'''
#include <algorithm>
#include <cstdio>
#include <cstring>
#include "NativeIOA2Core.h"
constexpr uint32_t kPeriodFrames = 480, kChannels = 2;
@MARKS@
struct Shared {uint32_t speaker_running, speaker_volume, output_epoch; uint64_t speaker_anchor_host; int16_t *speaker_ring;};
using NativeIOA2SharedStateT = Shared;
#define NativeIOA2SharedState NativeIOA2SharedStateT
struct {bool guardOff, tone, wrote; uint32_t toneAtten, toneAt, atten, mode, lag, unwritten, epoch, inFlight; uint64_t first, base, next, done; Shared *ioa2; struct {uint32_t cut;} guard; int limiter;} gAudio;
int16_t kSine[64]; volatile int32_t amethyst_audio_ioa2[16], amethyst_audio_gaps[10]; uint64_t gNow;   // ticks, 19.2 MHz
uint32_t guard_gain(uint32_t q, uint32_t) {return q;} void limiter_run(int *, int16_t *, uint32_t) {}
uint64_t nowMs() {return gNow / 19200;} uint64_t mach_absolute_time() {return gNow;}
void absolutetime_to_nanoseconds(uint64_t t, uint64_t *ns) {*ns = t * 10000 / 192;}
@BEGIN@
@FILL@
constexpr uint32_t R = NATIVE_IOA2_RING_FRAMES, kTick = 400, kFirst = 500, kMs = 19200;
static int16_t ring[R * 2], out[960];
int gLead = 99999;
int run(bool old, uint32_t coldMs, uint32_t warmMs, uint32_t block) {
    Shared s{}; s.speaker_ring = ring; s.speaker_volume = 100;
    memset((void *)&gAudio, 0, sizeof gAudio); memset((void *)amethyst_audio_gaps, 0, sizeof amethyst_audio_gaps);
    gAudio.ioa2 = &s; gAudio.lag = 4640; gNow = 1000 * kMs;
    NativeIOA2Config cfg{}, c{}; native_ioa2_config_set_slew_19_2mhz(&cfg); native_ioa2_config_normalize(&cfg, &c);
    NativeIOA2Slew slew{}; slew.enabled = 1; for (int i = 0; i < 3; ++i) slew.cum_extra[i] = c.zts_slew_cum_extra[i];
    NativeIOA2ClockState clock{};
    double zs = 0, zh = 0, rate = 1.0 / kFirst, last = 0; uint64_t written = 0; int back = 0;
    auto startIO = [&] {memset(ring, 0, sizeof ring); native_ioa2_clock_reset(&clock, gNow); zs = 0; zh = (double)gNow; rate = 1.0 / kFirst; last = 0; written = 0;
        s.speaker_anchor_host = gNow; s.speaker_running = 1; s.output_epoch++;};
    auto ios = [&] {const double t = zs + ((double)gNow - zh) * rate; if (t < last - 480) ++back; last = std::max(last, t);
        while ((double)written < t + 144 + block) {for (uint32_t i = 0; i < block; ++i) ring[(written + i) % R * 2] = ring[(written + i) % R * 2 + 1] = 77; written += block;}};
    auto submit = [&] {while (gAudio.inFlight < 4) {fill(out, gAudio.next++); gAudio.inFlight++;}};
    startIO();
    const NativeIOA2Timebase tb{kTick, 1};
    auto tick = [&] {uint64_t st = 0, ht = 0;
        if (native_ioa2_clock_tick(&clock, &tb, &slew, gNow, &st, &ht)) {rate = ((double)st - zs) / ((double)ht - zh); zs = (double)st; zh = (double)ht;}};
    for (uint32_t i = 0; i < coldMs; ++i) {
        gNow += kMs; if (!old && i % 30 == 29) tick();   // the ticks between the amplifiers
        ios();
    }
    uint64_t runFirst = 0; if (old) {gAudio.epoch = s.output_epoch;} else beginRun();
    submit();
    for (uint32_t t = 1; t < 6000; ++t) {
        gNow += kMs;
        if (t == warmMs) startIO();
        if (s.output_epoch != gAudio.epoch) {if (old) {gAudio.epoch = s.output_epoch; gAudio.first = gAudio.next;} else beginRun();}
        ios();
        if (t % 10) continue;
        tick();                                                 // serve() does this before every answer
        gAudio.inFlight--; gAudio.done++;
        uint64_t st = 0, ht = 0; bool z = false;
        if (old) z = native_ioa2_clock_on_dma(&clock, &slew, (gAudio.done - runFirst) * 480, gNow, &st, &ht);
        else if (gAudio.done > gAudio.first) z = native_ioa2_clock_on_dma(&clock, &slew, gAudio.base + (gAudio.done - gAudio.first) * 480, gNow, &st, &ht);
        if (z) {rate = ((double)st - zs) / ((double)ht - zh); zs = (double)st; zh = (double)ht; if (rate > 1.02 / kTick) ++back;}
        submit();
    }
    gLead = std::min(gLead, (int)amethyst_audio_gaps[4]);
    return amethyst_audio_gaps[0] * 1000 + back;
}
int main(int argc, char **) {
    const bool old = argc > 1; int bad = 0, n = 0, worst = 0;
    for (uint32_t block : {512u, 1024u, 2048u}) for (uint32_t cold = 20; cold <= 300; cold += 20) for (uint32_t warm = 1500; warm < 1700; warm += 11) {
        const int r = run(old, cold, warm, block); ++n; if (r) {++bad; if (r > worst) worst = r; if (!old && bad < 8) printf("cold %u warm %u block %u: gaps %d back %d\n", cold, warm, block, r / 1000, r % 1000);}
    }
    printf("%s start: %d of %d with gaps or a time jump (worst %d gaps)\n", old ? "old" : "new", bad, n, worst / 1000); printf("least lead at the end %d frames\n", gLead);
    return old ? !bad : bad != 0;
}
'''
with tempfile.TemporaryDirectory() as d:
    d = Path(d); (d / 'm.cpp').write_text(MAIN.replace('@MARKS@', marks).replace('@BEGIN@', body('void beginRun() {')).replace('@FILL@', body('void fill(int16_t *dst, uint64_t n) {')))
    core = root / 'drivers/NativeIOA2Audio'
    subprocess.run(['gcc', '-O2', '-c', '-I', str(core / 'include'), '-I', str(core / 'src'), str(core / 'src/NativeIOA2Core.c'), '-o', str(d / 'c.o')], check=True)
    subprocess.run(['g++', '-std=c++17', '-O2', '-Wall', '-I', str(core / 'include'), '-I', str(core / 'src'), str(d / 'm.cpp'), str(d / 'c.o'), '-o', str(d / 't')], check=True)
    subprocess.run([str(d / 't'), 'old'], check=True)
    subprocess.run([str(d / 't')], check=True)
print('PASS')
