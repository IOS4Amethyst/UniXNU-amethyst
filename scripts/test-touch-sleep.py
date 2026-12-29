#!/usr/bin/env python3
"""Host test of the touch controller's sleep (AmethystTouchEvents.cpp): the real code of the reset, wake and frame loop's start against a
fake controller that answers only after the vendor's start sequence."""
import subprocess, tempfile
from pathlib import Path
ROOT = Path(__file__).resolve().parents[1]
text = (ROOT / 'package/touch/AmethystTouchEvents.cpp').read_text()
part = text[text.index('namespace {\nvolatile uint32_t *resetIo;'):text.index('void frameWorker(void *,wait_result_t) {')]
loop = text[text.index('        if(touchSleep) {\n'):text.index('        ++fstats.polls;\n        if(irqLevel()) {\n            if(!(fstats.polls&255))')]
CODE = r'''
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cstdarg>
#include <cstdlib>
enum {GoodixBerlinConfirmBytes = 8, GoodixBerlinConfirmValue = 0xaa, GoodixBerlinBootOptionAddress = 0x10000, AmethystResetSettleMs = 4, AmethystFirmwareBootMs = 100, AMETHYST_REST_THERMAL = 20};
static uint64_t us = 1000000; static bool off; static uint32_t line = 2; static uint64_t upAt, bootAt; static bool optionOk, frameReady; static int badStarts, resets, touched; static uint64_t wakeAt;
static void advance() {   // the chip: with the reset up, the option written 3 to 50 ms after it, frames from 90 ms later
    static uint32_t was = 2;
    if (line != was) {was = line; if (line == 2) {upAt = us; optionOk = false; bootAt = 0;} else {++resets; frameReady = false; optionOk = false; bootAt = 0;}}
    if (bootAt && us - bootAt >= 90000) {frameReady = true;}
    if (wakeAt && us >= wakeAt) {off = false; wakeAt = 0;}
}
static void IOSleep(unsigned ms) {advance(); us += ms * 1000; advance();}
static void amethyst_rest_sleep(unsigned, unsigned) {IOSleep(500);}
static uint64_t nowUs() {return us;} static uint64_t nowMs() {return us / 1000;} static bool screenOff() {return off;}
static int engineObject, *engine = &engineObject; static uint8_t frame[64], ftx[64], frx[64]; static uint32_t frameBlock = 0x20000; static bool hidDown;
static uint32_t irqLevel() {advance(); return !frameReady;}
static int frameClear() {frameReady = true; ++touched; return 0;}
static uint8_t option[8];
static int amethyst_goodix_write(int *, uint32_t a, const uint8_t *d, size_t n, uint8_t *, uint8_t *, size_t) {
    advance(); if (line != 2 || a != GoodixBerlinBootOptionAddress) abort();
    const uint64_t since = us - upAt; if (since < 3000 || since > 50000 || badStarts > 0) {if (badStarts > 0) --badStarts; memset(option, 0, 8); return 0;}
    memcpy(option, d, n); optionOk = true; bootAt = us; return 0;}
static int amethyst_goodix_read(int *, uint32_t a, uint8_t *d, size_t n, uint8_t *, uint8_t *, size_t) {
    advance(); if (line != 2) abort(); if (a == GoodixBerlinBootOptionAddress) memcpy(d, option, n); else d[0] = frameReady ? 0x80 : 0; return 0;}
@PART@
static uint64_t lastFrameUs, touchedUs, offSince;
static void turns(uint64_t ms) {for (const uint64_t end = us + ms * 1000; us < end;) {
@LOOP@
        IOSleep(4);}}
static int faults; static void expect(const char *n, bool ok) {printf("  %s %s\n", ok ? "ok   " : "FAULT", n); faults += !ok;}
int main() {
    resetIo = &line; touchSleep = 1; frameReady = true;
    turns(5000); expect("screen on: never in reset", !resets && !amethyst_touch_rest[1]);
    off = true; turns(1500); off = false; turns(100); expect("off for 1.5 s: not put to sleep", !resets);
    off = true; hidDown = true; turns(5000); expect("a finger down: stays awake", !resets); hidDown = false;
    wakeAt = us + 60000000; turns(59000); expect("asleep until the screen comes on", amethyst_touch_rest[1] == 1 && amethyst_touch_rest[2] == 1 && line == 2 && frameReady);
    printf("        awake after %u ms\n", amethyst_touch_rest[5]); expect("first try, under 130 ms", amethyst_touch_rest[5] < 130 && !amethyst_touch_rest[3]);
    badStarts = 3; off = true; wakeAt = us + 10000000; turns(12000); expect("a refused start is repeated", amethyst_touch_rest[2] == 2 && amethyst_touch_rest[3] == 1 && frameReady && touchSleep);
    badStarts = 1000; off = true; wakeAt = us + 10000000; turns(14000); expect("five refused starts: given up for now", amethyst_touch_rest[4] == 1 && line == 2 && !frameReady);
    badStarts = 0; off = true; wakeAt = us + 10000000; turns(12000); expect("the next unlock brings touch back", frameReady && amethyst_touch_rest[4] == 1);
    for (int i = 0; i < 200; ++i) {badStarts = i % 5; off = true; wakeAt = us + 2000000 + i * 7000; turns(5500); if (off || line != 2 || !frameReady) {++faults; printf("%d off %d line %u ready %d bad %d\n", i, off, line, frameReady, badStarts);}}
    expect("200 locks and unlocks, some at the moment it goes to sleep", !faults);
    return faults != 0;
}
'''
with tempfile.TemporaryDirectory() as w:
    w = Path(w); (w / 't.cpp').write_text(CODE.replace('@PART@', part).replace('@LOOP@', loop).replace('__asm__ volatile("dsb sy" ::: "memory");', ''))
    subprocess.run(['clang++', '-std=gnu++20', '-O1', '-g', '-Wall', '-Wno-unused', '-fsanitize=undefined,address', '-fno-sanitize-recover=all', w / 't.cpp', '-o', w / 't'], check=True)
    r = subprocess.run([w / 't']).returncode
raise SystemExit('FAILED' if r else print('PASS'))
