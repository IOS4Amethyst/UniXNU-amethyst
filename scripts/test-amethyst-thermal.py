#!/usr/bin/env python3
"""Host test of the temperature limits: the real AmethystThermal.cpp, CpuFreqProbe.cpp and patched GPU governor against fake registers.

usage: test-amethyst-thermal.py [--gpu-probe FILE]   (default: scripts/log/GpuPowerProbe.cpp at the archive's BOARD_PIN)
The fake sensor pages are really read only (mprotect), so a store to them would crash the test. Time is simulated."""
import argparse, os, re, subprocess, tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
parser = argparse.ArgumentParser(); parser.add_argument('--gpu-probe', type=Path); args = parser.parse_args()

# Sensor addresses and zones: checked against the devicetree when it is there (read only reference copy).
dt = ROOT.parents[1] / 'refs/dt/qcom/volcano-thermal.dtsi'
if dt.is_file():
    text = dt.read_text()
    for c, (tm, srot) in enumerate(((0xc228000, 0xc222000), (0xc229000, 0xc223000))):
        assert re.search(rf'tsens{c}: tsens{c}@{tm:x} .*?<0x0{tm:x} 0x1ff>.*?<0x0{srot:x} 0x1ff>', text, re.S)
    zones = {(int(c), int(s)): n for n, c, s in re.findall(r'\n\t([\w-]+) \{\n(?:\t\t[^\n]*\n)*?\t\tthermal-sensors = <&tsens(\d) (\d+)>', text)}
    names = {(0, s) for s in range(15)} | {(1, s) for s in range(14) if s != 6}
    assert set(zones) == names, set(zones) ^ names
    assert {k for k, n in zones.items() if n.startswith('gpuss')} == {(1, 4), (1, 5)}
    assert {k for k, n in zones.items() if n.startswith('cpu-0')} == {(0, s) for s in range(11, 15)}
    assert {k for k, n in zones.items() if n.startswith(('cpu-1', 'cpuss'))} == {(0, s) for s in range(1, 11)}
    assert zones[1, 8] == 'ddr'
    assert re.search(r'gpuss-0 \{.*?gpu0_tj_cfg: tj_cfg \{\s*temperature = <95000>;\s*hysteresis = <5000>', text, re.S)
    print('devicetree: addresses, zones and the GPU trip match')
else:
    print('devicetree: reference copy not present, skipped')

FAKE = r'''
#pragma once
#include <cstdint>
#include <cstddef>
#include <cstdio>
#include <cstring>
typedef void *thread_t; typedef int wait_result_t, kern_return_t;
#define KERN_SUCCESS 0
#define weak_import weak
enum {kIOMapAnywhere = 1, kIOMapInhibitCache = 0x100, kIOMapReadOnly = 0x1000};
void *fakeMap(uint64_t base, uint64_t size, unsigned options);
struct IOMemoryMap {void *va; uint64_t getVirtualAddress() {return (uint64_t)va;}};
struct IODeviceMemory {uint64_t b, n;
    static IODeviceMemory *withRange(uint64_t b, uint64_t n) {return new IODeviceMemory{b, n};}
    IOMemoryMap *map(unsigned o) {void *p = fakeMap(b, n, o); return p ? new IOMemoryMap{p} : nullptr;}
    void release() {delete this;}};
struct IOLock {}; inline IOLock *IOLockAlloc() {static IOLock l; return &l;} inline void IOLockLock(IOLock *) {} inline void IOLockUnlock(IOLock *) {}
void IOSleep(unsigned ms); uint64_t mach_absolute_time();
inline void absolutetime_to_nanoseconds(uint64_t a, uint64_t *n) {*n = a;} inline void nanoseconds_to_absolutetime(uint64_t n, uint64_t *a) {*a = n;}
typedef unsigned boolean_t; enum {kMillisecondScale = 1000000};
inline void clock_interval_to_absolutetime_interval(uint32_t n, uint32_t scale, uint64_t *a) {*a = (uint64_t)n * scale;}
int PE_parse_boot_argn(const char *, void *, int);
kern_return_t kernel_thread_start(void (*)(void *, wait_result_t), void *, thread_t *);
typedef const void *event_t; enum {THREAD_UNINT, THREAD_AWAKENED};
#define THREAD_CONTINUE_NULL nullptr
wait_result_t assert_wait_deadline(event_t, int, uint64_t); wait_result_t thread_block(void *); kern_return_t clear_wait(thread_t, int); void thread_wakeup(event_t);
inline void thread_deallocate(thread_t) {} inline thread_t current_thread() {return nullptr;} inline void thread_set_thread_name(thread_t, const char *) {}
'''
MAIN = r'''
#include "fake.h"
#include "AmethystThermalPolicy.h"
#include <csetjmp>
#include <cstdlib>
#include <functional>
#include <map>
#include <string>
#include <sys/mman.h>
#include <unistd.h>
#include <vector>
extern "C" {extern volatile uint32_t amethyst_thermal_limits[8]; void sheng_cpufreq_probe(void); unsigned amethyst_thermal_row(unsigned, char *, unsigned);
uint64_t sheng_cpu_idle_mach(int); void amethyst_rest_wake(void); extern volatile uint32_t amethyst_rest_stats[3]; volatile uint32_t native_legacy_panel_off, native_adreno_submit_ibs[4];
extern volatile uint32_t native_gpu_off_rest[4] __attribute__((weak)); extern volatile uint32_t native_gpu_dcvs[15]; volatile uint32_t native_hid_input_events[8]; extern volatile uint32_t native_gpu_thermal[3] __attribute__((weak));}
void gpuTest(void *, wait_result_t); extern unsigned gpuPerf, gpuBw; extern uint64_t gpuBusy;
static uint64_t now = 5000000000ull; static int faults; static std::map<std::string, unsigned> argsMap; static unsigned failMap;
static std::map<std::string, unsigned> chosen; static bool gpuIdle;
extern "C" {volatile int32_t native_battery_stats[16]; volatile uint32_t native_adreno_method_stats[16][4];
// XNU's timer limits (embedded table) and its Edge matrix, pset 0 small and 1 fast cores, as native-d94-edge-matrix.patch leaves it
struct {uint32_t a[4]; int32_t shift[5]; uint64_t max[5]; int32_t qosShift[6]; uint64_t qosMax[6]; boolean_t limited[6];} tcoal_prio_params =
    {{}, {}, {}, {3, 2, 1, -2, -15, -15}, {1000000, 5000000, 20000000, 75000000, 10000000000ull, 10000000000ull}, {}};
struct Edge {uint32_t flags, weight;}; Edge edges[2][2][6]; unsigned edgeSets; extern volatile uint32_t amethyst_cpu_mix[3], amethyst_timer_slop[5];
volatile uint32_t armcpu_cpu_init_completed; uint8_t sched_num_psets = 2;
void sched_edge_matrix_get(Edge *m, bool *w, uint64_t, uint64_t) {for (unsigned i = 0; i < 24; ++i) if (w[i]) m[i] = edges[i / 12][i / 6 % 2][i % 6];}
void sched_edge_matrix_set(Edge *m, bool *w, uint64_t, uint64_t) {++edgeSets; for (unsigned i = 0; i < 24; ++i) if (w[i]) edges[i / 12][i / 6 % 2][i % 6] = m[i];}}
static void edgeDefaults() {for (unsigned b = 0; b < 6; ++b) {edges[0][0][b] = edges[1][1][b] = {3, 0}; edges[1][0][b] = {0, 0}; edges[0][1][b] = {b ? 2u : 3u, 64};}}
extern "C" bool amethyst_chosen_u32(const char *n, uint32_t *v) {auto i = chosen.find(n); if (i == chosen.end()) return false; *v = i->second; return true;}
static uint8_t *pages[4], *writable[4]; static uint32_t epss[3][0x400];
static const uint64_t bases[4] = {0x0c228000, 0x0c229000, 0x0c222000, 0x0c223000};
uint64_t mach_absolute_time() {return now;}
void *fakeMap(uint64_t base, uint64_t size, unsigned options) {
    for (unsigned i = 0; i < 4; ++i) if (base == bases[i]) {
        if (!(options & kIOMapReadOnly) || size > 0x200) abort();
        return failMap >> i & 1 ? nullptr : pages[i];
    }
    for (unsigned d = 0; d < 3; ++d) if (base == 0x17d91000ull + 0x1000 * d) return epss[d];
    abort();
}
int PE_parse_boot_argn(const char *n, void *v, int) {auto i = argsMap.find(n); if (i == argsMap.end()) return 0; *(unsigned *)v = i->second; return 1;}
// Each kernel thread runs as a coroutine: IOSleep returns to the scheduler below.
#include <ucontext.h>
struct Thread {ucontext_t c; std::vector<char> stack; uint64_t wake; bool stopped; const void *event; unsigned runs;}; static std::vector<Thread *> threads; static Thread *running; static ucontext_t scheduler;
static void (*startFn)(void *, wait_result_t);
static void trampoline() {startFn(nullptr, 0); running->wake = ~0ull; swapcontext(&running->c, &scheduler);}
static bool refuseThreads;
kern_return_t kernel_thread_start(void (*fn)(void *, wait_result_t), void *, thread_t *) {
    if (refuseThreads) return 5;
    Thread *t = new Thread; t->stack.resize(262144); t->stopped = false; t->event = nullptr; t->runs = 0; getcontext(&t->c); t->c.uc_stack.ss_sp = t->stack.data(); t->c.uc_stack.ss_size = t->stack.size(); t->c.uc_link = nullptr;
    makecontext(&t->c, trampoline, 0); t->wake = now; threads.push_back(t);
    Thread *before = running; ucontext_t back = scheduler; startFn = fn; running = t; swapcontext(&scheduler, &t->c); running = before; scheduler = back; return 0;}
void IOSleep(unsigned ms) {running->wake = now + ms * 1000000ull; swapcontext(&running->c, &scheduler);}
wait_result_t assert_wait_deadline(event_t e, int, uint64_t at) {running->event = e; running->wake = at; return 0;}
wait_result_t thread_block(void *) {swapcontext(&running->c, &scheduler); running->event = nullptr; return 0;}
kern_return_t clear_wait(thread_t, int) {running->wake = now; running->event = nullptr; return 0;}
void thread_wakeup(event_t e) {for (Thread *t : threads) if (t->event == e) {t->wake = now; t->event = nullptr;}}
static bool cpuIdle, framesOn; static int cpuLoad = -1; static uint64_t idleSum;   // percent of every CPU, when a test sets it
static void each(uint64_t ms, const std::function<void()> &check = [] {}) {
    for (const uint64_t end = now + ms * 1000000; now < end;) {
        now += 1000000; if (cpuLoad >= 0) idleSum += (100 - cpuLoad) * 10000; if (framesOn) native_adreno_method_stats[5][0] = native_adreno_method_stats[5][0] + 1; gpuBusy += gpuIdle ? 0 : 19200;                       // the GPU and every CPU stay fully busy: maximum demand
        for (Thread *t : threads) if (!t->stopped && t->wake <= now) {++t->runs; running = t; swapcontext(&scheduler, &t->c); running = nullptr;}
        for (unsigned d = 0; d < 3; ++d) epss[d][0x20 / 4] = epss[d][0x100 / 4 + epss[d][0x320 / 4]] & 0xff;
        check();
    }
}
uint64_t sheng_cpu_idle_mach(int) {return cpuLoad >= 0 ? idleSum : cpuIdle ? now : 0;}
static void reg(unsigned page, unsigned off, uint32_t v) {*(uint32_t *)(writable[page] + off) = v;}
static void temp(unsigned c, unsigned s, int mc, bool valid = true) {reg(c, 0xa0 + 4 * s, ((uint32_t)(mc / 100) & 0xfff) | (valid ? 1u << 21 : 0));}
static void all(int mc) {for (unsigned s = 0; s < 15; ++s) temp(0, s, mc); for (unsigned s = 0; s < 14; ++s) temp(1, s, mc);}
static uint32_t khz(unsigned d) {return (epss[d][0x100 / 4 + epss[d][0x320 / 4]] & 0xff) * 19200;}
static void expect(const char *name, bool ok) {printf("  %s %s\n", ok ? "ok   " : "FAULT", name); faults += !ok;}
static bool full() {return gpuPerf == 9 && khz(0) == 94 * 19200 && khz(1) == 125 * 19200 && khz(2) == 130 * 19200;}
static bool safe() {return gpuPerf == 6 && khz(0) <= 94 * 19200 * 3 / 4 && khz(1) <= 125 * 19200 * 3 / 4 && khz(2) <= 130 * 19200 * 3 / 4 && khz(1) > 1500000;}
int main(int argc, char **argv) {
    const std::string test = argv[1];
    for (unsigned i = 0; i < 4; ++i) {                       // one page seen twice: read only for the driver, writable for the test
        const int fd = memfd_create("r", 0); if (ftruncate(fd, 4096)) return 9;
        writable[i] = (uint8_t *)mmap(nullptr, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0); pages[i] = (uint8_t *)mmap(nullptr, 4096, PROT_READ, MAP_SHARED, fd, 0);
    }
    for (unsigned i = 2; i < 4; ++i) {reg(i, 0, 0x20080000); reg(i, 4, 1);}
    const unsigned maxL[3] = {94, 125, 130};                 // 1804, 2400 and 2496 MHz, the levels in the device log
    for (unsigned d = 0; d < 3; ++d) {epss[d][0] = 1; for (unsigned i = 0; i < 40; ++i) {unsigned l = 34 + 6 * i; if (l > maxL[d]) l = maxL[d]; epss[d][0x40 + i] = 1u << 30 | 4u << 16 | l;}}
    argsMap = {{"sheng-cpufreq", 4}, {"sheng-gpu-dcvs", 1}, {"sheng-gpu-level", 9}};
    all(45000);
    if (test == "log-only") argsMap["thermal"] = 1;
    if (test == "off") argsMap["thermal"] = 0;
    if (test == "off-chosen") chosen["amethyst-thermal"] = 0;
    if (test == "warm-off") chosen["amethyst-comfort"] = 0;
    if (test == "rest") chosen["amethyst-gpu-rest"] = 1000;
    if (test == "off-rest" || test == "no-off-rest") {chosen["amethyst-gpu-rest"] = 1000; if (test == "off-rest") {chosen["amethyst-loop-rest"] = 1; chosen["amethyst-gpu-off"] = 1;}}
    if (test == "nomap") failMap = 2;                        // tsens1, which has the GPU's sensors
    if (test == "version") {reg(2, 0, 0x10000000); reg(3, 0, 0x10000000);}
    if (test == "disabled") {reg(2, 4, 0); reg(3, 4, 0);}
    if (test == "nothread") refuseThreads = true;
    edgeDefaults();
    if (test == "mix" || test == "mix-odd") {chosen["amethyst-edge-spill"] = 1; chosen["amethyst-work-top"] = 45; chosen["amethyst-timer-slop"] = 2; if (test == "mix-odd") {edges[1][0][0] = {3, 64}; tcoal_prio_params.qosMax[3] = 50000000;}}
    sheng_cpufreq_probe();
    refuseThreads = false; if (test == "nothread") {}        // the CPU governor's thread was refused too; only the GPU's runs
    thread_t dummy; kernel_thread_start(gpuTest, nullptr, &dummy);
    each(1000);
    const char *what = argv[1];
    if (test == "limit") {
        expect("cool: every maximum is the stock one", full());
        temp(1, 4, 94900); each(1000); expect("GPU at 94.9: no limit below the stock trip", full());
        temp(1, 5, 95000); each(20000); expect("GPU sensor 5 at 95.0: down to 264 MHz in time, CPUs untouched", gpuPerf == 1 && khz(1) == 125 * 19200 && khz(0) == 94 * 19200);
        temp(1, 4, 92000); temp(1, 5, 92000); each(3000); expect("92: held between clear and trip", gpuPerf == 1);
        temp(1, 4, 90000); temp(1, 5, 90000); each(1100); expect("90: comes back one level per half second", gpuPerf >= 2 && gpuPerf <= 4);
        for (unsigned i = 0; i < 5; ++i) {native_hid_input_events[6] = native_hid_input_events[6] + 1; each(20);}
        expect("a touch boost does not pass the limit", gpuPerf <= 4);
        each(5000); expect("full again after the release", full());
        const uint64_t start = now; uint64_t took = 0; temp(1, 4, 105000); each(500, [&] {if (!took && gpuPerf == 1) took = (now - start) / 1000000;});
        printf("        105 degrees: 264 MHz after %u ms\n", (unsigned)took); expect("105: the lowest level within 140 ms", took && took <= 140);
        temp(1, 4, 45000); temp(1, 5, 45000); each(6000);
        temp(0, 7, 100000); each(60); each(3000); expect("a P core at 100: both P domains at 40 %, E and GPU untouched", khz(1) <= 960000 && khz(2) <= 998400 && khz(0) == 94 * 19200 && gpuPerf == 9);
        temp(0, 7, 91000); each(8000); expect("P back at full below 92", full());
        temp(0, 12, 108000); each(300); expect("an E core at 108: the E domain at 40 %", khz(0) <= 94 * 19200 * 4 / 10 && khz(1) == 125 * 19200);
        temp(0, 12, 45000); each(8000); expect("nothing left over", full());
        unsigned top = 0, bad = 0, seed = 1;
        for (unsigned i = 0; i < 3000; ++i) {seed = seed * 1103515245 + 12345; const unsigned r = seed >> 16; temp(r % 2, (r >> 1) % 14, (int)((r >> 3) % 1300) * 100, (r & 7) != 0); each(20, [&] {if (gpuPerf > top) top = gpuPerf; bad += khz(0) > 94 * 19200 || khz(1) > 125 * 19200 || khz(2) > 130 * 19200;});}
        expect("random readings never raise anything above the stock maximum", top <= 9 && !bad);
    } else if (test == "lost") {
        expect("cool: full", full());
        for (unsigned s = 0; s < 15; ++s) temp(0, s, 45000, false); for (unsigned s = 0; s < 14; ++s) temp(1, s, 45000, false);
        each(200); expect("a short loss changes nothing", full());
        each(500); expect("no valid value: safe maximum", safe());
        all(45000); each(500); expect("recovers", full());
        all(45000); temp(1, 4, 3000000 / 10 - 1); temp(1, 5, 300000); each(600); expect("implausible values count as lost, for the GPU only", gpuPerf == 6 && khz(1) == 125 * 19200);
        all(45000); each(500); threads[0]->stopped = true; each(900); expect("a stopped sampler is tolerated for under 1 s", full());
        each(400); expect("then: safe maximum", safe());
        threads[0]->stopped = false; all(110000); each(500); const uint32_t hot = khz(1);
        for (unsigned s = 0; s < 15; ++s) temp(0, s, 110000, false); for (unsigned s = 0; s < 14; ++s) temp(1, s, 110000, false);
        each(1000); expect("sensors lost while hot: the limit does not rise to the safe maximum", gpuPerf == 1 && khz(1) == hot && hot <= 960000);
        threads[0]->stopped = true; each(1500); expect("the same with the sampler stopped", gpuPerf == 1 && khz(1) == hot);
    } else if (test == "nomap") expect("tsens1 does not map: GPU safe, CPUs keep their sensors", gpuPerf == 6 && khz(1) == 125 * 19200);
    else if (test == "version" || test == "disabled") expect("controllers refused: safe maximum", safe());
    else if (test == "rest" || test == "no-rest") {
        const bool on = test == "rest"; auto busyFor = [](unsigned ms) {gpuIdle = false; each(ms);}; auto idleFor = [](unsigned ms) {gpuIdle = true; each(ms);};
        busyFor(3000); expect("busy: 1050 MHz", gpuPerf == 9);
        idleFor(400); expect(on ? "0.4 s pause: rests at 510 MHz" : "0.4 s pause: 264 MHz as before", gpuPerf == (on ? 3u : 1u));
        busyFor(40); expect("full load: 1050 MHz again within 40 ms", gpuPerf == 9);
        busyFor(3000); idleFor(1500); expect("1.5 s pause: 264 MHz", gpuPerf == 1);
        busyFor(40); expect("full load after a long pause: 1050 MHz within 40 ms", gpuPerf == 9);
        // One 60 Hz frame's work after a pause: how fast the clock is, on average, while the first 50 ms of it run.
        const unsigned mhz[10] = {0, 264, 362, 510, 644, 688, 763, 895, 960, 1050};
        for (unsigned pause : {300u, 1500u}) {busyFor(3000); idleFor(pause); double sum = 0; unsigned n = 0; gpuIdle = false; each(50, [&] {sum += mhz[gpuPerf]; ++n;});
            printf("        first 50 ms after a %u ms pause: %.0f MHz on average\n", pause, sum / n);}
        temp(1, 4, 105000); temp(1, 5, 105000); busyFor(500); expect("hot: 264 MHz", gpuPerf == 1);
        unsigned high = 0; for (unsigned i = 0; i < 20; ++i) {gpuIdle = true; each(300, [&] {if (gpuPerf > high) high = gpuPerf;}); gpuIdle = false; each(100, [&] {if (gpuPerf > high) high = gpuPerf;});}
        expect("hot: neither the rest nor the wake passes the limit", high == 1);
        temp(1, 4, 45000); temp(1, 5, 45000); busyFor(6000); expect("full again", gpuPerf == 9);
        idleFor(60000); expect("a long pause ends at 264 MHz", gpuPerf == 1);
    } else if (test == "warm" || test == "warm-off") {
        const bool on = test == "warm"; auto battery = [](int c) {native_battery_stats[4] = c;}; const uint32_t p = 125 * 19200;
        battery(4500); each(3000); expect("battery driver not running: no limit", full());
        native_battery_stats[0] = 4; battery(4090); each(2000); expect("40.9 degrees: full speed", full());
        if (!on) {battery(4700); each(3000); expect("switched off: full speed at 47", full());}
        else {
            battery(4100); each(2000); expect("41: GPU one level down, CPU 90 %", gpuPerf == 8 && khz(1) <= p * 9 / 10 && khz(1) > p * 8 / 10);
            battery(4010); each(2000); expect("40.1: held", gpuPerf == 8);
            battery(4300); each(2000); expect("43: three levels down, CPU 75 %", gpuPerf == 6 && khz(1) <= p * 3 / 4 && khz(1) > p * 65 / 100);
            battery(4500); each(2000); expect("45: five levels down, CPU 60 %", gpuPerf == 4 && khz(1) <= p * 6 / 10 && khz(1) > p / 2);
            for (unsigned i = 0; i < 5; ++i) {native_hid_input_events[6] = native_hid_input_events[6] + 1; each(20);}
            expect("a touch does not pass it", gpuPerf == 4);
            battery(0); each(2000); expect("no reading: held", gpuPerf == 4);
            battery(4390); temp(1, 4, 105000); each(500); expect("the chip's own limit still goes lower", gpuPerf == 1);
            temp(1, 4, 45000); each(8000); expect("43.9: back to three levels down", gpuPerf == 6);
            battery(3990); each(8000); expect("39.9: full speed", full());
        }
    } else if (test == "off-rest" || test == "no-off-rest") {
        // threads: 0 the temperature sampler, 1 the CPU governor, 2 the GPU governor
        const bool on = test == "off-rest"; unsigned from[3];
        auto count = [&](unsigned ms) {for (unsigned i = 0; i < 3; ++i) from[i] = threads[i]->runs; each(ms); for (unsigned i = 0; i < 3; ++i) from[i] = threads[i]->runs - from[i];};
        auto submit = [] {native_adreno_submit_ibs[0] = native_adreno_submit_ibs[0] + 1; if (&native_gpu_off_rest && native_gpu_off_rest[1]) amethyst_rest_wake();};
        cpuIdle = gpuIdle = true; count(10000);
        expect("screen on and idle: the loops keep their rate, the GPU its vote", from[0] >= 90 && from[1] >= 500 && from[2] >= 500 && gpuPerf == 1 && gpuBw == 1);
        native_legacy_panel_off = 1; each(5000); count(10000);
        printf("        screen off, 10 s: sampler %u, CPU governor %u, GPU governor %u runs, bandwidth row %u\n", from[0], from[1], from[2], gpuBw);
        if (!on) expect("switches off: all as before", from[1] >= 500 && from[2] >= 500 && gpuBw == 1);
        else {
            expect("switches on: 2, 10 and 4 a second, no bandwidth", from[0] <= 21 && from[1] <= 101 && from[2] <= 41 && gpuBw == 0);
            each(37); submit(); each(2); expect("work: the bandwidth is back within 2 ms", gpuBw != 0);
            gpuIdle = false; each(500); expect("full load with the screen off: full speed", gpuPerf == 9);
            gpuIdle = true; each(700); expect("idle for less than a second: vote kept", gpuBw != 0); each(3800); expect("idle again: no bandwidth", gpuBw == 0);
            cpuIdle = false; each(400); count(1000); expect("busy CPUs: the governor runs at its usual rate and full speed", from[1] >= 50 && full() == (gpuPerf == 9) && khz(1) == 125 * 19200);
            cpuIdle = true; each(3000); all(110000); each(700); expect("hot with the screen off: seen within 0.7 s", khz(1) <= 960000);
            count(1000); expect("hot: sampled at the fast rate", from[0] >= 45);
            all(45000); each(20000); count(2000); expect("cool again: slow", from[0] <= 5 && from[1] <= 21);
            each(113); native_legacy_panel_off = 0; amethyst_rest_wake(); each(2); expect("screen on: the bandwidth is back within 2 ms", gpuBw == 1);
            count(1000); expect("and the loops at their usual rate", from[0] >= 9 && from[1] >= 50 && from[2] >= 50);
            submit(); gpuIdle = false; cpuIdle = false; each(300); expect("full speed", full());
        }
    } else if (test == "mix" || test == "no-mix" || test == "mix-odd") {
        const bool on = test == "mix"; const Edge *way = edges[1][0], *back = edges[0][1];
        if (on) expect("the scheduler has no cores yet: nothing written", !edgeSets && amethyst_cpu_mix[1] == 1);
        armcpu_cpu_init_completed = 1; each(100);
        bool same = true; for (unsigned b = 0; b < 6; ++b) same = same && back[b].weight == 64 && back[b].flags == (b ? 2u : 3u) && edges[0][0][b].flags == 3 && !edges[0][0][b].weight && edges[1][1][b].flags == 3;
        expect("the other ways stay as they were", same);
        if (on) {bool open = true; for (unsigned b = 0; b < 6; ++b) open = open && way[b].flags == 3 && way[b].weight == 64;
            expect("fast to small is open for every kind of thread, weight 64", open && amethyst_cpu_mix[0] == 1 && !amethyst_cpu_mix[1]);
            expect("timers: 5, 20 and 75 ms became 2, the rest stays", tcoal_prio_params.qosMax[0] == 1000000 && tcoal_prio_params.qosMax[1] == 2000000 && tcoal_prio_params.qosMax[2] == 2000000 && tcoal_prio_params.qosMax[3] == 2000000 && tcoal_prio_params.qosMax[4] == 10000000000ull);
        } else {expect("the matrix is left alone", !edgeSets && !amethyst_cpu_mix[0]); if (test == "mix-odd") expect("unknown tables are reported", amethyst_cpu_mix[1] == 2 && amethyst_timer_slop[1] == 1 && tcoal_prio_params.qosMax[1] == 5000000);}
        if (test != "mix-odd") {
            idleSum = 0; cpuLoad = 50; each(3000); expect("half busy, no frames: not at the top", khz(1) < 125 * 19200 * 3 / 4);
            framesOn = true; each(100); expect(on ? "frames and half busy: every domain at the top within 0.1 s" : "frames and half busy: not at the top, as before", on ? khz(0) == 94 * 19200 && khz(1) == 125 * 19200 && khz(2) == 130 * 19200 : khz(1) < 125 * 19200 * 3 / 4);
            cpuLoad = 20; each(500); expect("frames with little work: below the top", khz(1) < 125 * 19200 * 3 / 4);
            cpuLoad = 50; all(110000); each(1000); expect("hot: the limit wins", khz(1) <= 960000); all(45000); each(8000);
            framesOn = false; each(1000); expect("no more frames: below the top", khz(1) < 125 * 19200 * 3 / 4);
        }
    } else if (test == "nothread") expect("no sampler thread: GPU safe", gpuPerf == 6);
    else {all(120000); each(3000); expect(what, full()); if (test == "off" || test == "off-chosen") {char r[400]; expect("off: no row", !amethyst_thermal_row(0, r, sizeof r));}}
    for (unsigned i = 0; i < 2; ++i) for (unsigned size : {400u, 40u}) {
        char *row = (char *)malloc(size); if (amethyst_thermal_row(i, row, size) && size == 400) {printf("        (%zu) %s\n", strlen(row), row); expect("row fits", strlen(row) < 399);} free(row);}
    if (&native_gpu_thermal) printf("        [thermal gpu] ceiling=%u lowest=%u limited=%uw\n", native_gpu_thermal[0], native_gpu_thermal[2], native_gpu_thermal[1]);
    fflush(stdout); _exit(faults != 0);
}
'''
GPU_HEAD = r'''
#include "fake.h"
#include "AmethystThermalPolicy.h"
unsigned gpuPerf = 9, gpuBw = 9; uint64_t gpuBusy;
extern "C" {volatile uint32_t native_gpu_perf_vote[2] = {9, 9}, native_gpu_mhz;}
static struct {unsigned gpu_count; struct {uint64_t hz;} gpu[16];} gStartup = {10, {{0}, {264000000}, {362000000}, {510000000}, {644000000}, {688000000}, {763000000}, {895000000}, {960000000}, {1050000000}}};
static unsigned gBootPerf = 9;
static unsigned bootArg(const char *n, unsigned v) {PE_parse_boot_argn(n, &v, 4); return v;}
static void gpuTimeFences() {}
static int gxVote(void *, unsigned perf, unsigned bw, uint32_t *) {gpuPerf = perf; gpuBw = bw; return 0;}
extern "C" {extern volatile uint32_t native_legacy_panel_off; volatile uint32_t native_gpu_off_rest[4]; void amethyst_rest_sleep(unsigned, unsigned); void amethyst_rest_wake(void);}
static unsigned ShengGmuPerfVote(unsigned level, unsigned *bw) {*bw = level; return level;}
'''
with tempfile.TemporaryDirectory() as work:
    w = Path(work)
    for name in ('IOKit/IOService.h', 'IOKit/IOLib.h', 'IOKit/IOMemoryDescriptor.h', 'IOKit/IODeviceMemory.h', 'pexpert/pexpert.h', 'kern/thread.h', 'mach/mach_time.h'):
        (w / name).parent.mkdir(parents=True, exist_ok=True); (w / name).write_text('#include "fake.h"\n')
    (w / 'fake.h').write_text(FAKE); (w / 'main.cpp').write_text(MAIN)
    probe = w / 'GpuPowerProbe.cpp'
    pin = re.search(r"BOARD_PIN = '(\w+)'", (ROOT / 'scripts/build-amethyst-adreno-archive.py').read_text())[1]
    probe.write_bytes(args.gpu_probe.read_bytes() if args.gpu_probe else subprocess.check_output(['git', '-C', str(ROOT), 'show', pin + ':scripts/log/GpuPowerProbe.cpp']))
    env = dict(os.environ, GIT_CEILING_DIRECTORIES=str(w.parent))
    def gpu(name):
        text = probe.read_text()
        a, b, c = text.index('volatile uint32_t native_gpu_dcvs[15];'), text.index('uint64_t gpuBusyTicks() {'), text.index('uint64_t gpuMHz(unsigned level)')
        body = 'extern "C" {\n' + text[a:b] + 'static uint64_t gpuBusyTicks() {return gpuBusy;}\n' + text[c:text.index('void startGpuDcvs()')]
        if 'uint64_t gpuCycles() {' in body:   # reads the GPU's cycle counter
            f = body.index('uint64_t gpuCycles() {'); body = body[:f] + 'static uint64_t gpuCycles() {return 0;}' + body[body.index('\n}\n', f) + 2:]
        (w / name).write_text(GPU_HEAD + body + '\nvoid gpuTest(void *a, wait_result_t b) {gpuDcvsThread(a, b);}\n')
    def build(name, out):
        subprocess.run(['clang++', '-std=gnu++20', '-g', '-O1', '-Wall', '-Wno-unused-function', '-Wno-pointer-bool-conversion', '-Wno-tautological-pointer-compare', '-fsanitize=undefined,bounds',
                        '-fno-sanitize-recover=all', '-I', w, '-I', ROOT / 'package', w / 'main.cpp', w / name, w / 'arm.cpp', ROOT / 'package/AmethystThermal.cpp', '-o', w / out], check=True)
    # The one ARM instruction in CpuFreqProbe.cpp is a barrier.
    (w / 'arm.cpp').write_text((ROOT / 'package/CpuFreqProbe.cpp').read_text().replace('__asm__ volatile("dsb sy" ::: "memory");', ''))
    for patch in ('a810-reset-check-mmio.patch', 'a810-thermal-dcvs.patch', 'a810-rest-level.patch', 'a810-real-clock.patch', 'a810-off-rest.patch'):
        if patch == 'a810-thermal-dcvs.patch': gpu('before.cpp')
        subprocess.run(['git', 'apply', '--whitespace=error', ROOT / 'patches/gpu-board' / patch], cwd=w, env=env, check=True)
    gpu('after.cpp'); build('before.cpp', 'before'); build('after.cpp', 'after')
    old = subprocess.run([w / 'before', 'limit'], capture_output=True, text=True)
    assert old.returncode == 1 and 'FAULT GPU sensor 5' in old.stdout, 'the unpatched GPU governor must fail the hot test: ' + old.stdout + old.stderr
    print('unpatched GPU governor: stays at 1050 MHz when hot, as expected')
    failed = 0
    for test in ('limit', 'lost', 'nomap', 'version', 'disabled', 'nothread', 'log-only', 'off', 'off-chosen', 'warm', 'warm-off', 'rest', 'no-rest', 'off-rest', 'no-off-rest', 'mix', 'no-mix', 'mix-odd'):
        print(test, flush=True); failed += subprocess.run([w / 'after', test]).returncode != 0
    raise SystemExit(f'{failed} test(s) failed' if failed else print('PASS'))
