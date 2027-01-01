#!/usr/bin/env python3
"""Host test of the playback gap counter: the real fill() of AmethystAudioProbe.cpp against an endpoint that writes in time, late, or not at all."""
import subprocess, tempfile
from pathlib import Path
text = (Path(__file__).resolve().parents[1] / 'package/audio/AmethystAudioProbe.cpp').read_text()
start = text.index('void fill(int16_t *dst, uint64_t n) {'); end = text.index('\n}\n', start) + 3
marks = '\n'.join(l for l in text.split('\n') if l.startswith(('constexpr int16_t kReadLeft', 'constexpr uint32_t kEarlyFrames', 'constexpr uint32_t kExactLag', 'constexpr uint32_t kLateFrames', 'constexpr int64_t kJumpTo', 'constexpr int64_t kEarly', 'int16_t gEarly')))
MAIN = r'''
#include <cstdint>
#include <cstdio>
#include <cstring>
constexpr uint32_t kPeriodFrames = 480, kChannels = 2, NATIVE_IOA2_RING_FRAMES = 8192, NATIVE_IOA2_QUICK_SHORT = 2048, NATIVE_IOA2_QUICK_STEP = 2880, NATIVE_IOA2_QUICK_PAST = 9056;
@MARKS@
struct NativeIOA2SharedState {uint32_t speaker_running, speaker_volume; int16_t *speaker_ring;};
struct {bool guardOff, tone, wrote, begun, early, exact; int64_t earlyFrom, earlyTo; uint32_t toneAtten, toneAt, atten, mode, lag, late, unwritten; uint64_t first, base; NativeIOA2SharedState *ioa2; struct {uint32_t cut;} guard; int limiter;} gAudio;
int16_t kSine[64]; volatile int32_t amethyst_audio_ioa2[16], amethyst_audio_gaps[35];
uint32_t native_ioa2_volume_q15(uint32_t) {return 32768;} uint32_t guard_gain(uint32_t q, uint32_t) {return q;} void limiter_run(int *, int16_t *, uint32_t) {}
uint64_t nowMs() {return 1234;}
void soften(int16_t *, const uint8_t *, uint32_t, bool) {}
@FILL@
#define CHECK(c) do {if (!(c)) {printf("FAIL %d: %s\n", __LINE__, #c); return 1;}} while (0)
static int16_t ring[8192 * 2]; static int16_t val(uint64_t t) {return (int16_t)(1 + t % 30000);}
static void put(uint64_t at, uint32_t n) {for (uint32_t i = 0; i < n; ++i) {ring[(at + i) % 8192 * 2] = val(at + i); ring[(at + i) % 8192 * 2 + 1] = (int16_t)-val(at + i);}}
int main() {
    NativeIOA2SharedState s{1, 100, ring}; gAudio.ioa2 = &s; gAudio.begun = true; gAudio.lag = 2400; gAudio.first = 3;
    int16_t out[960]; uint64_t written = 0;
    for (uint64_t n = 3; n < 400; ++n) {                       // the reader takes (n-3)*480-2400; iOS writes 512 at a time, 600 ahead
        const int64_t read = (int64_t)(n - 3) * 480 - 2400;
        const bool late = n == 200 || n == 201;                // iOS misses two turns, then goes on at the present time
        if (!late) {if (n == 202) written = (uint64_t)read + 100; while ((int64_t)written < read + 1080) {put(written, 512); written += 512;}}
        fill(out, n);
        for (int i = 0; i < 480; ++i) {
            const int64_t t = read + i;
            if (t < 0) CHECK(!out[2 * i]);
            else if (n < 200 || n > 202) CHECK(out[2 * i] == val((uint64_t)t) && out[2 * i + 1] == -val((uint64_t)t));
            else CHECK(!out[2 * i] || out[2 * i] == val((uint64_t)t));       // late: silence, never old sound
        }
        if (n == 199) CHECK(!amethyst_audio_gaps[0] && amethyst_audio_gaps[3] >= 600);
    }
    CHECK(amethyst_audio_gaps[0] == 1 && amethyst_audio_gaps[1] > 0 && amethyst_audio_gaps[1] < 1440 && amethyst_audio_gaps[2] == 1234);
    const int32_t frames = amethyst_audio_gaps[1];
    for (uint64_t n = 400; n < 420; ++n) fill(out, n);         // iOS stops writing and the endpoint ends: not a gap
    gAudio.first = 420; written = 0;
    for (uint64_t n = 420; n < 500; ++n) {const int64_t read = (int64_t)(n - 420) * 480 - 2400; while ((int64_t)written < read + 1080) {put(written, 512); written += 512;} fill(out, n);}
    CHECK(amethyst_audio_gaps[0] == 1 && amethyst_audio_gaps[1] == frames);
    printf("audio gaps: PASS (one late turn counted, %d frames silent, a stop is no gap)\n", frames); return 0;
}
'''
with tempfile.TemporaryDirectory() as d:
    d = Path(d); (d / 'm.cpp').write_text(MAIN.replace('@MARKS@', marks).replace('@FILL@', text[start:end]))
    subprocess.run(['g++', '-std=c++17', '-Wall', '-fsanitize=address,undefined', str(d / 'm.cpp'), '-o', str(d / 't')], check=True)
    subprocess.run([str(d / 't')], check=True)

# The real soften(): no step larger than the sound's own at a gap, whatever the gap's place and length; untouched sound elsewhere.
a = text.index('struct Soften {'); soft = text[a:text.index('\n}\n', a) + 3]
fade = next(l for l in text.split('\n') if l.startswith('constexpr uint32_t kFadeFrames'))
SOFT = r"""
#include <cmath>
#include <initializer_list>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
constexpr uint32_t kPeriodFrames = 480, kChannels = 2;
@FADE@
@SOFT@
int main() {
    int worst = 0, cut = 0, runs = 0;
    for (uint32_t at = 960; at < 1920; at += 7) for (uint32_t len : {1u, 2u, 40u, 95u, 96u, 97u, 300u, 480u, 1500u, 3000u}) {
        gSoft = {{}, {}, 0, kFadeFrames, true}; ++runs;
        int before = 0; int raw = 0;
        for (uint32_t n = 0; n < 12; ++n) {
            int16_t dst[960]; uint8_t silent[480]; int16_t want[480];
            for (uint32_t i = 0; i < 480; ++i) {
                const uint32_t t = n * 480 + i; silent[i] = t >= at && t < at + len;
                want[i] = silent[i] ? 0 : (int16_t)std::lround(30000 * std::cos(t * 0.02));   // starts at its highest: the edge must stay
                dst[2 * i] = want[i]; dst[2 * i + 1] = (int16_t)-want[i];
            }
            soften(dst, silent, 480, n == 0);
            for (uint32_t i = 0; i < 480; ++i) {
                const uint32_t t = n * 480 + i;
                if (abs(dst[2 * i] + dst[2 * i + 1]) > 1) {printf("FAIL channels\n"); return 1;}
                if (t < at || t >= at + len + kFadeFrames) {if (dst[2 * i] != want[i]) {printf("FAIL changed at %u (gap %u+%u)\n", t, at, len); return 1;}}
                else if (t >= at + kFadeFrames && t < at + len && dst[2 * i]) {printf("FAIL not silent\n"); return 1;}
                if (t) {if (abs(dst[2 * i] - before) > worst) worst = abs(dst[2 * i] - before); if (abs(want[i] - raw) > cut) cut = abs(want[i] - raw);}
                before = dst[2 * i]; raw = want[i];
            }
        }
    }
    if (worst > 1300) {printf("FAIL step %d\n", worst); return 1;}
    printf("soften: PASS (%d gaps, largest step %d of 30000, was %d)\n", runs, worst, cut); return 0;
}
"""
with tempfile.TemporaryDirectory() as d:
    d = Path(d); (d / 's.cpp').write_text(SOFT.replace('@FADE@', fade).replace('@SOFT@', soft))
    subprocess.run(['g++', '-std=c++17', '-Wall', '-fsanitize=address,undefined', str(d / 's.cpp'), '-o', str(d / 's')], check=True)
    subprocess.run([str(d / 's')], check=True)
