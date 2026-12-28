#!/usr/bin/env python3
"""Host test of the boot clock: the real AmethystClock.cpp and AmethystSpmiRead.h against a fake SPMI arbiter whose clock keeps running."""
import subprocess, tempfile
from pathlib import Path
ROOT = Path(__file__).resolve().parents[1]
FAKE = r'''
#pragma once
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <initializer_list>
#define weak_import weak
enum {kIOMapInhibitCache = 0x100, kIOMapReadOnly = 0x1000}; typedef unsigned IOOptionBits;
extern uint8_t *core, *obs;
struct IOMemoryMap {void *va; uint64_t getVirtualAddress() {return (uint64_t)va;} void release() {}};
struct IODeviceMemory {uint64_t b;
    static IODeviceMemory *withRange(uint64_t b, uint64_t) {return new IODeviceMemory{b};}
    IOMemoryMap *map(unsigned o) {if (b == 0xc400000 && !(o & kIOMapReadOnly)) abort(); return new IOMemoryMap{b == 0xc400000 ? core : b == 0xc440000 ? obs : (abort(), nullptr)};}
    void release() {delete this;}};
void IODelay(unsigned); uint64_t mach_absolute_time();
inline void absolutetime_to_nanoseconds(uint64_t a, uint64_t *n) {*n = a;}
int PE_parse_boot_argn(const char *, void *, int);
'''
MAIN = r'''
#include "fake.h"
uint8_t *core, *obs; uint32_t gRtc, gBase, gOffset, gStep; bool gFault; unsigned gReads; uint64_t gUp;
void IODelay(unsigned) {} uint64_t mach_absolute_time() {return gUp * 1000000000ull;}
int PE_parse_boot_argn(const char *n, void *v, int) {uint32_t x = !strcmp(n, "clock-base") ? gBase : !strcmp(n, "clock-offset") ? gOffset : (abort(), 0u); if (!x) return 0; memcpy(v, &x, 4); return 1;}
static uint32_t fr(uintptr_t a) {return *(volatile uint32_t *)a;}
static void fw(uintptr_t a, uint32_t v) {
    if (a != (uintptr_t)obs + 5 * 0x20) {printf("write outside the clock's channel\n"); exit(1);}
    if ((v >> 27) != 1) {printf("not a read command\n"); exit(1);}
    const unsigned reg = (v >> 4) & 255; if (reg < 0x48 || reg > 0x4b) {printf("register %x\n", reg); exit(1);}
    *(uint32_t *)(a + 0x18) = (gRtc >> (8 * (reg - 0x48))) & 255; *(uint32_t *)(a + 8) = gFault ? 5 : 1; gRtc += gStep; ++gReads;
}
#include "clock_host.inc"
#define CHECK(c) do {if (!(c)) {printf("FAIL %d: %s\n", __LINE__, #c); return 1;}} while (0)
static void reset() {memset((void *)amethyst_clock_stats, 0, sizeof amethyst_clock_stats); gMapped = false; gChannel = -1; gFault = false; gStep = 0; gUp = 7;}
int main() {
    core = (uint8_t *)calloc(1, 0x3000); obs = (uint8_t *)calloc(1, 0x8000);
    *(uint32_t *)core = 0x70010000; *(uint32_t *)(core + 4) = 16;
    auto map = [](unsigned i, uint32_t ppid) {*(uint32_t *)(core + 0x2000 + 4 * i) = ppid << 8;}; map(3, 0x062); map(5, 0x061);
    const uint32_t B = 1798450000, R = 40000000;
    reset(); gBase = 0; gOffset = 0; CHECK(native_clock_now() == 0 && !gReads); native_clock_set(B); CHECK(!gReads && !amethyst_clock_stats[5]);
    gBase = 5; CHECK(native_clock_now() == 0);
    reset(); gBase = B; gRtc = R; CHECK(native_clock_now() == B + 7 && amethyst_clock_stats[0] == 1 && amethyst_clock_stats[2] == R);
    native_clock_set(B + 5000); CHECK(amethyst_clock_stats[4] == B + 5000 - R && amethyst_clock_stats[5] == 1);
    native_clock_set(100); CHECK(amethyst_clock_stats[5] == 1);                                     // iOS going back to 1970 is not a time
    reset(); gOffset = B + 5000 - R; gRtc = R + 86400; CHECK(native_clock_now() == B + 5000 + 86400 && amethyst_clock_stats[0] == 2);
    reset(); gRtc = 10; CHECK(native_clock_now() == B + 7 && amethyst_clock_stats[0] == 1);         // the clock chip lost its power
    reset(); gRtc = R + 6u * 366 * 86400; CHECK(native_clock_now() == B + 7);                       // too far ahead
    reset(); gRtc = R; gFault = true; CHECK(native_clock_now() == B + 7 && amethyst_clock_stats[3] == 5); native_clock_set(B + 9); CHECK(!amethyst_clock_stats[5]);
    for (uint32_t s : {0x023456ffu, 0x0234fffeu, 0x02fffffdu, 0x02fffffcu}) {                         // the clock ticks between the byte reads
        reset(); gRtc = s; gStep = 1; gOffset = B; CHECK(native_clock_now() - B - s <= 9);
    }
    reset(); map(5, 0x063); CHECK(native_clock_now() == B + 7 && amethyst_clock_stats[3] == 19);    // no such channel
    reset(); gRtc = R; gOffset = 0; map(5, 0x061); map(9, 0x061); CHECK(native_clock_now() == B + 7 && gChannel == 5 && amethyst_clock_stats[2] == R && amethyst_clock_stats[7] == (6u << 16 | 2));   // two owners
    printf("clock: PASS (%u register reads, no other register, no write)\n", gReads); return 0;
}
'''
with tempfile.TemporaryDirectory() as d:
    d = Path(d); (d / 'fake.h').write_text(FAKE); (d / 'main.cpp').write_text(MAIN)
    text = (ROOT / 'package/AmethystClock.cpp').read_text()
    for old, new in (('__asm__ volatile("ldr %w0, [%1]" : "=r"(v) : "r"(a) : "memory");', 'v = fr(a);'),
                     ('__asm__ volatile("str %w0, [%1]\\n\\tdsb sy" :: "r"(v), "r"(a) : "memory");', 'fw(a, v);')):
        assert text.count(old) == 1, old
        text = text.replace(old, new)
    text = '\n'.join(l for l in text.split('\n') if not l.startswith('#include <') and 'AmethystSpmiRead.h' not in l)
    (d / 'clock_host.inc').write_text('#include "AmethystSpmiRead.h"\n' + text)
    subprocess.run(['g++', '-std=c++17', '-g', '-Wall', '-Wno-address', '-fsanitize=address,undefined', f'-I{d}', f'-I{ROOT}/package/touch', str(d / 'main.cpp'), '-o', str(d / 't')], check=True)
    subprocess.run([str(d / 't')], check=True, env={'ASAN_OPTIONS': 'detect_leaks=0'})
