// amethyst: copied unchanged from rootstockos/UniXNU-asteroids package/CpuFreqProbe.cpp (e12eb61, BSD-2-Clause-Patent).
// Same SoC: amethyst's volcano.dtsi has cpufreq_hw qcom,cpufreq-epss at 17d91000/17d92000/17d93000 and qcom,freq-domain
// 0 for cpus 0-3 (A520), 1 for 4-6 (A720), 2 for 7, as below; sheng_cpu_idle_mach comes from AmethystCpuIdle.c.
// No touch boost or GPU frame floor here yet (their counters are weak and absent). iOS 27 D94: started from LegacyDisplayProbe's late
// probe; sheng_cpu_idle_mach comes from patches/xnu/native-d94-cpu-idle.patch (UniXNU-sheng zzye-sheng-cpu-idle.patch).
// amethyst: mode 4 also obeys AmethystThermal.cpp's limits, which only lower a domain's maximum (thermalTop).
// SPDX-License-Identifier: BSD-2-Clause-Patent
// asteroids (T35): sheng's CpuFreqProbe.cpp (UniXNU-sheng 08cde20) for the SM7635 EPSS frequency domains. The three domain
// windows are at sheng's addresses (the 3a's live DT: qcom,cpufreq-epss, iomem freq-domain0/1/2 at 17d91000/17d92000/17d93000);
// the domains hold 4, 3 and 1 CPUs (volcano.dtsi qcom,freq-domain: cpus 0-3 A520, 4-6 A720, 7 the A720 prime).
// amethyst: the L3 cache does have its own speed (volcano.dtsi qcom_l3_dcvs_hw, mainline milos.dtsi qcom,milos-epss-l3, 0x17d90000).
// /chosen amethyst-l3: 1 reads it only, 2 lets mode 4 vote it from the clusters' speeds (AmethystL3Policy.h). Both also sample the
// memory's speed, apart for windows with and without GPU frames, screen on.
// Default-off CPU frequency control for the EPSS frequency domains. `sheng-cpufreq=<n>`:
//   1  read-only: report each domain's enable bit, current/requested level and its highest LUT entry
//   2  additionally request that highest non-turbo level in domain 0 (the boot CPU's cluster)
//   3  the same in every domain once it reads enabled
//   4  a governor for the domains (below)
// Optional `sheng-cpufreq-cap=<MHz>`: mode 3 requests the highest non-turbo level at or below it.
// Register layout is the qcom-cpufreq-hw "epss" data of the pinned mainline tree (reg_enable 0x0, reg_domain_state 0x20,
// reg_dcvs_ctrl 0xb0, reg_freq_lut 0x100 with 4-byte rows, reg_perf_state 0x320, per-core perf_state rows +4*i for the
// policy's other CPUs when dcvs_ctrl bit 0 is set); the three domain windows come from the cpufreq@17d91000 node,
// their CPU counts from the cpus' qcom,freq-domain (4, 3, 1 on the 3a; 3, 4, 1 on sheng).
// LUT row: bits 31:30 source, 18:16 core count (1 = turbo), 7:0 L value; an L value is a
// multiple of the 19.2 MHz bi_tcxo_div2 clock, source 0 is GPLL0/2.
// A cluster whose cores are all off reads enable 0 and state 0 (int-143 read at 7 s, before the secondary cores ran), so the
// probe maps the windows once and sheng_cpufreq_poll(), called every log round, votes each domain the first time it reads
// enabled and refreshes the row. Nothing here is validated on the device until a boot has shown it.
// Mode 4's governor runs every 16 ms: a CPU's busy share is 1 - its idle time over the window (sheng_cpu_idle_mach, a kernel helper
// over recount), a domain's the share of its busiest CPU. The domain gets the lowest LUT level at or above 1.25 x busy x its current
// frequency (schedutil's margin), the highest allowed level once a CPU is 90 % busy (a hispeed jump); it goes up at once and down only
// after 4 windows in a row that asked for less. Levels stay between `sheng-cpufreq-min=<MHz>` (default 0) and mode 3's highest
// non-turbo level (or the cap). The XNU CPU numbers follow the ADT cpu order (board.toml cpu_regs): on the 3a cpus 0-3 are the
// A520 cores (domain 0, the E cluster), cpus 4-6 the A720 cores (domain 1), cpu 7 the A720 prime (domain 2).
// Touch boost: when the touch report count moves, the P domains (1, 2) hold their highest allowed level until
// `sheng-cpufreq-boost-ms=<ms>` (default 1000, 0 = off) after the last report, so an app launch or a scroll starts at full speed
// instead of ramping by 1.25x per window. Outside a boost the P domains stop at the lowest level at or above half their highest
// one, and go lower only after 12 windows in a row under 10 % busy.
// Frame floor: GPU submits (NativeAdreno's submit count) in 2 of the last 4 windows keep every domain at or above
// `sheng-cpufreq-frame-pct=<n>` (default 60) % of its highest level for `sheng-cpufreq-frame-ms=<ms>` (default 300, 0 = off), the E
// domain included: on sheng the render server also runs on the A510 cores (i566 profile: 23 % of backboardd's samples on cpus 0-2)
// and they sat at 307 MHz. i565 held the P domains at the top during frames and counted a domain's busy share as the sum of its CPUs: d1 then
// never left 2803 MHz (99 % busy), so both are gone; a touch still holds the P domains at the top.
// Work floor: /chosen amethyst-work-top=<n> (20 to 90, off without it). While frames are drawn a domain whose busiest CPU is at least n %
// busy runs at its highest level. A frame is work on the CPU, then on the GPU, then on the CPU again: no CPU ever looks full, and without
// this the A720 cores averaged 1.9 of 2.4 GHz in a WebGL test that was short of time in every frame.
// Throttle count: in a window where a domain's busiest CPU was at least half busy, its domain state (the frequency the hardware
// runs, which also drops while the whole cluster idles) under 80 % of the vote counts as a throttled window, with the lowest seen.
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <pexpert/pexpert.h>
#include <kern/thread.h>
#include <mach/mach_time.h>
#include "AmethystRest.h"
#include "AmethystThermalPolicy.h"
#include "AmethystL3Policy.h"

extern "C" {
char native_cpufreq_row[120];
volatile uint32_t native_cpufreq_stage;
// Mode 4, per domain over the last 10 s: level changes, mean MHz, mean busy % of the busiest CPU
volatile uint32_t native_cpufreq_gov[9];
// Mode 4: touch boosts started since boot
volatile uint32_t native_cpufreq_boosts;
// Mode 4: frame floors started, 16 ms windows spent in one
volatile uint32_t native_cpufreq_frame[2];
// Mode 4, per domain: busy windows (busiest CPU >= 50 %), throttled ones among them, lowest domain state (MHz) in a throttled one
volatile uint32_t native_cpufreq_throttle[9];
// /chosen amethyst-l3: [0] switch, [1] table rows (0: refused), [2] lowest and [3] highest MHz, [4] state and [5] vote register before the
// first vote; over the last 10 s: [6] changes, [7] mean MHz voted, [8] mean MHz run; [9] vote register now;
// memory MHz low/mean/high with GPU frames [10..12] and without [13..15]
volatile uint32_t amethyst_l3_stats[16];
extern volatile uint32_t native_adreno_method_stats[20][4] __attribute__((weak_import));
extern volatile uint32_t native_hid_input_events[8] __attribute__((weak_import));
extern volatile uint32_t amethyst_thermal_limits[8] __attribute__((weak_import));
extern volatile uint32_t native_legacy_panel_off __attribute__((weak_import));   // 1 while the panel sleeps (AmethystPanel.cpp)
void amethyst_thermal_probe(void) __attribute__((weak_import));
uint64_t sheng_cpu_idle_mach(int cpu);
}

namespace {
constexpr uint64_t kDomainBase[3] = {0x17d91000, 0x17d92000, 0x17d93000};
constexpr unsigned kDomainCpus[3] = {4, 3, 1};
constexpr uint64_t kWindowSize = 0x1000;
constexpr uint32_t kRegEnable = 0x0, kRegDomainState = 0x20, kRegDcvsCtrl = 0xb0, kRegFreqLut = 0x100, kRegPerfState = 0x320;
constexpr unsigned kLutEntries = 40;
constexpr uint32_t kXoKHz = 19200;        // bi_tcxo_div2
constexpr uint32_t kGpllHalfKHz = 300000; // GPLL0 600 MHz / CLK_HW_DIV 2

struct Window {
    IOMemoryMap *map;
    uintptr_t va;
    int voted;          // level written, -1 none
    uint32_t votedKHz;
    uint32_t preKHz;    // domain state the first time it read enabled, before the vote
};
Window gDomain[3];
unsigned gMode;
uint32_t gCapKHz;
IOLock *gLock;

uint32_t rd32(uintptr_t base, uint32_t reg) {return *reinterpret_cast<volatile uint32_t *>(base + reg);}
void wr32(uintptr_t base, uint32_t reg, uint32_t value) {
    *reinterpret_cast<volatile uint32_t *>(base + reg) = value;
    __asm__ volatile("dsb sy" ::: "memory");
}
uint32_t lutKHz(uint32_t row) {return (row >> 30) ? kXoKHz * (row & 0xff) : kGpllHalfKHz;}

// Highest non-turbo LUT level (at or below the cap when one is set); the table ends at two equal frequencies.
int pickLevel(uintptr_t va, bool turboMatters, uint32_t *khzOut, unsigned *rowsOut) {
    int best = -1; uint32_t bestKHz = 0, prev = 0; unsigned rows = 0;
    for (unsigned i = 0; i < kLutEntries; ++i) {
        uint32_t row = rd32(va, kRegFreqLut + i * 4);
        uint32_t khz = lutKHz(row);
        if (i > 0 && khz == prev) break;
        rows = i + 1;
        prev = khz;
        if (turboMatters && ((row >> 16) & 7) == 1) continue;
        if (gCapKHz && khz > gCapKHz) continue;
        if (khz >= bestKHz) {best = (int)i; bestKHz = khz;}
    }
    if (khzOut) *khzOut = bestKHz;
    if (rowsOut) *rowsOut = rows;
    return best;
}

bool mapWindow(Window &w, uint64_t base) {
    IODeviceMemory *memory = IODeviceMemory::withRange(base, kWindowSize);
    w.map = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    if (memory) memory->release();
    w.va = w.map ? static_cast<uintptr_t>(w.map->getVirtualAddress()) : 0;
    w.voted = -1;
    return w.va != 0;
}

void voteDomain(unsigned d) {
    Window &w = gDomain[d];
    uint32_t khz = 0;
    int level = pickLevel(w.va, true, &khz, nullptr);
    if (level < 0) return;
    w.preKHz = (rd32(w.va, kRegDomainState) & 0xff) * kXoKHz;
    wr32(w.va, kRegPerfState, (uint32_t)level);
    if (rd32(w.va, kRegDcvsCtrl) & 1)
        for (unsigned c = 1; c < kDomainCpus[d]; ++c) wr32(w.va, kRegPerfState + c * 4, (uint32_t)level);
    w.voted = level;
    w.votedKHz = khz;
}

void refreshRow() {
    char *out = native_cpufreq_row;
    const size_t cap = sizeof(native_cpufreq_row);
    unsigned n = (unsigned)snprintf(out, cap, "CPUFREQ");
    for (unsigned d = 0; d < 3 && n < cap; ++d) {
        Window &w = gDomain[d];
        if (!w.va) {n += (unsigned)snprintf(out + n, cap - n, " d%u:nomap", d); continue;}
        uint32_t enable = rd32(w.va, kRegEnable) & 1, state = (rd32(w.va, kRegDomainState) & 0xff) * kXoKHz / 1000;
        if (w.voted >= 0)
            n += (unsigned)snprintf(out + n, cap - n, " d%u:e%u c%u v%d@%u pre%u", d, enable, state, w.voted, w.votedKHz / 1000,
                                    w.preKHz / 1000);
        else
            n += (unsigned)snprintf(out + n, cap - n, " d%u:e%u c%u p%u", d, enable, state, rd32(w.va, kRegPerfState));
    }
}

// Mode 4: the governor (see the header).
constexpr int kCpuDomain[] = {0, 0, 0, 0, 1, 1, 1, 2};
constexpr unsigned kCpus = sizeof kCpuDomain / sizeof kCpuDomain[0];
struct Levels {
    unsigned count;
    uint8_t index[kLutEntries];   // LUT rows in ascending frequency, non-turbo, within the floor and the cap
    uint32_t khz[kLutEntries];
};
Levels gLevels[3];
uint32_t gFloorKHz;
unsigned gBoostMs, gFrameMs, gFramePct;

void buildLevels(unsigned d) {
    Levels &l = gLevels[d];
    l.count = 0;
    uint32_t prev = 0;
    for (unsigned i = 0; i < kLutEntries; ++i) {
        const uint32_t row = rd32(gDomain[d].va, kRegFreqLut + i * 4), khz = lutKHz(row);
        if (i > 0 && khz == prev) break;
        prev = khz;
        if (((row >> 16) & 7) == 1 || (gCapKHz && khz > gCapKHz)) continue;
        unsigned at = l.count;
        while (at > 0 && l.khz[at - 1] > khz) {l.khz[at] = l.khz[at - 1]; l.index[at] = l.index[at - 1]; --at;}
        l.khz[at] = khz; l.index[at] = (uint8_t)i; ++l.count;
    }
    // Drop the levels under the floor, keeping at least the highest.
    unsigned first = 0;
    while (first + 1 < l.count && l.khz[first] < gFloorKHz) ++first;
    for (unsigned i = first; i < l.count; ++i) {l.khz[i - first] = l.khz[i]; l.index[i - first] = l.index[i];}
    l.count -= first;
}

void setLevel(unsigned d, unsigned at) {
    Window &w = gDomain[d];
    const uint32_t level = gLevels[d].index[at];
    wr32(w.va, kRegPerfState, level);
    if (rd32(w.va, kRegDcvsCtrl) & 1)
        for (unsigned c = 1; c < kDomainCpus[d]; ++c) wr32(w.va, kRegPerfState + c * 4, level);
    w.voted = (int)level;
    w.votedKHz = gLevels[d].khz[at];
}

// The highest level the temperature allows: the highest of the table without a limit, never below the lowest.
unsigned thermalTop(unsigned d) {
    const Levels &l = gLevels[d];
    unsigned top = l.count - 1;
    uint64_t ns = 0;
    uint32_t word = AMT_BLIND;
    if (&amethyst_thermal_limits) {
        const uint32_t sampled = __atomic_load_n(&amethyst_thermal_limits[4], __ATOMIC_ACQUIRE);   // before the clock: never in the future
        absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
        word = amt_effective(amethyst_thermal_limits[0], amethyst_thermal_limits[d ? 2 : 1], (uint32_t)(ns / 1000000), sampled);
    }
    if (!word) return top;
    const uint32_t limit = amt_cpu_khz(l.khz[top], word);
    while (top && l.khz[top] > limit) --top;
    return top;
}

bool panelOff() {return &native_legacy_panel_off && __atomic_load_n(&native_legacy_panel_off, __ATOMIC_ACQUIRE);}
int gRestEvent;

Window gL3, gMemoryClock;
AmethystL3 gL3Levels;
uint32_t gL3Mode;
constexpr uint32_t kRegL3Vote = 0x90, kRegMemoryPeriod = 0x50;
struct MemorySpeed {uint32_t low, high, reads; uint64_t sum;} gMemorySpeed[2];

void l3Start() {
    if (!gL3Mode || !mapWindow(gL3, 0x17d90000)) return;
    mapWindow(gMemoryClock, 0x240ba000);
    if (!(rd32(gL3.va, kRegEnable) & 1)) return;
    uint32_t rows[AMETHYST_L3_ROWS];
    for (unsigned i = 0; i < AMETHYST_L3_ROWS; ++i) rows[i] = rd32(gL3.va, kRegFreqLut + i * 4);
    amethyst_l3_stats[4] = (rd32(gL3.va, kRegDomainState) & 0xff) * kXoKHz / 1000;
    amethyst_l3_stats[5] = rd32(gL3.va, kRegL3Vote);
    if (!amethyst_l3_table(&gL3Levels, rows)) return;
    amethyst_l3_stats[1] = gL3Levels.count;
    amethyst_l3_stats[2] = gL3Levels.khz[0] / 1000;
    amethyst_l3_stats[3] = gL3Levels.khz[gL3Levels.count - 1] / 1000;
}
uint32_t gRestOn;        // /chosen amethyst-loop-rest
uint64_t gRestBeat;      // AMETHYST_BEAT_MS in mach time
void timerSlop();
unsigned gWorkPct;       // /chosen amethyst-work-top
bool edgeSpill();
}

extern "C" {
// [0] switch, [1] waits on the slow beat, [2] wakes asked for
volatile uint32_t amethyst_rest_stats[3];
// /chosen amethyst-timer-slop=N (1 to 20): user timers of the latency classes 1 to 3 (index 1, 2, 3 here) fire at most N ms late.
// XNU allows 5, 20 and 75 ms; WebKit's decode timer is suspected of the last one: it refills the video about 100 ms after it should.
// The background and the two "suspended" classes stay as they are, they save power. [0] the limit in force, [1] error,
// [2] to [4] the limits found, in us.
volatile uint32_t amethyst_timer_slop[5];
typedef struct {   // timer_coalescing_priority_params_t, osfmk/kern/timer_call.h
    uint32_t powergate, idleEntry, interruptLatency, resort;
    int32_t shift[5];
    uint64_t max[5];
    uint32_t qosShift[6];
    uint64_t qosMax[6];
    boolean_t qosLimited[6];
} TimerParams;
extern TimerParams tcoal_prio_params;
// /chosen amethyst-edge-spill=1: normal work may overflow from the fast cores to idle small ones, as in Apple's own XNU. Our scheduler
// patch closes that way for every kind of thread, so in the log of 2027-01-01 the A520 cores were 85 % idle beside fast cores at 96 %.
// The load is counted per priority: a thread of the user interface leaves only when such threads alone fill the fast cores.
// [0] 1 once it is on, [1] error: 1 no Edge scheduler yet, 2 unknown matrix, [2] windows of 16 ms in which amethyst-work-top raised a domain.
volatile uint32_t amethyst_cpu_mix[3];
typedef union {struct {uint32_t migrate : 1, steal : 1, rest : 30; uint32_t weight;}; uint64_t packed;} EdgeConfig;   // sched_clutch_edge, kern_types.h
extern uint8_t sched_num_psets;
extern volatile uint32_t armcpu_cpu_init_completed;
void sched_edge_matrix_get(EdgeConfig *matrix, bool *wanted, uint64_t flags, uint64_t psets);
void sched_edge_matrix_set(EdgeConfig *matrix, bool *changed, uint64_t flags, uint64_t psets);
bool amethyst_chosen_u32(const char *name, uint32_t *value);
void amethyst_rest_sleep(unsigned awakeMs, unsigned beats) {
    if (!gRestOn || !panelOff()) {IOSleep(awakeMs); return;}
    __atomic_fetch_add(&amethyst_rest_stats[1], 1u, __ATOMIC_RELAXED);
    assert_wait_deadline(event_t(&gRestEvent), THREAD_UNINT, amethyst_rest_deadline(mach_absolute_time(), gRestBeat, beats));
    // The panel may have come on, with its wake-up, before the line above.
    if (!panelOff()) clear_wait(current_thread(), THREAD_AWAKENED);
    thread_block(THREAD_CONTINUE_NULL);
}
void amethyst_rest_wake(void) {
    if (!gRestOn) return;
    __atomic_fetch_add(&amethyst_rest_stats[2], 1u, __ATOMIC_RELAXED);
    thread_wakeup(event_t(&gRestEvent));
}
}

namespace {
void governorThread(void *, wait_result_t) {
    bool calm = false;   // the screen is off and nothing kept a CPU busy in the last window
    uint64_t lastIdle[kCpus] = {}, lastT = mach_absolute_time();
    for (unsigned c = 0; c < kCpus; ++c) lastIdle[c] = sheng_cpu_idle_mach((int)c);
    unsigned cur[3] = {}, down[3] = {}, quiet[3] = {};
    bool ready[3] = {};
    uint64_t boostAbs = 0, boostEnd = 0;
    nanoseconds_to_absolutetime((uint64_t)gBoostMs * 1000000, &boostAbs);
    uint32_t touches = &native_hid_input_events ? native_hid_input_events[6] : 0;
    uint64_t frameAbs = 0, frameEnd = 0;
    nanoseconds_to_absolutetime((uint64_t)gFrameMs * 1000000, &frameAbs);
    uint32_t submits = &native_adreno_method_stats ? native_adreno_method_stats[5][0] : 0, recent = 0;
    uint64_t winNs = 0, khzNs[3] = {}, busyNs[3] = {};
    uint32_t changes[3] = {}, l3Changes = 0;
    uint64_t l3VotedNs = 0, l3RunNs = 0;
    uint32_t spill = 0;
    if (amethyst_chosen_u32("amethyst-edge-spill", &spill) && spill != 1) spill = 0;
    for (;;) {
        if (spill && edgeSpill()) spill = 0;
        if (calm) amethyst_rest_sleep(16, AMETHYST_REST_CPU); else IOSleep(16);
        const uint64_t t = mach_absolute_time(), dt = t - lastT;
        lastT = t;
        if (!dt) continue;
        if (boostAbs && &native_hid_input_events && native_hid_input_events[6] != touches) {
            touches = native_hid_input_events[6];
            if (t >= boostEnd) native_cpufreq_boosts = native_cpufreq_boosts + 1;
            boostEnd = t + boostAbs;
        }
        if (frameAbs && &native_adreno_method_stats) {
            const uint32_t now = native_adreno_method_stats[5][0];
            recent = ((recent << 1) | (now != submits)) & 15;
            submits = now;
            if (__builtin_popcount(recent) >= 2) {
                if (t >= frameEnd) native_cpufreq_frame[0] = native_cpufreq_frame[0] + 1;
                frameEnd = t + frameAbs;
            }
        }
        const bool framing = t < frameEnd;
        if (framing) native_cpufreq_frame[1] = native_cpufreq_frame[1] + 1;
        const bool boost = t < boostEnd;
        const bool screenOff = panelOff();
        uint64_t busy[3] = {};   // per mille of the busiest CPU
        for (unsigned c = 0; c < kCpus; ++c) {
            const uint64_t idle = sheng_cpu_idle_mach((int)c), di = idle - lastIdle[c];
            lastIdle[c] = idle;
            const uint64_t b = di >= dt ? 0 : (dt - di) * 1000 / dt;
            const int d = kCpuDomain[c];
            if (b > busy[d]) busy[d] = b;
        }
        // Playing music or a download is more than this: then every window counts, as with the screen on.
        calm = screenOff && busy[0] < 300 && busy[1] < 300 && busy[2] < 300;
        uint64_t ns = 0;
        bool raised = false;
        absolutetime_to_nanoseconds(dt, &ns);
        winNs += ns;
        IOLockLock(gLock);
        for (unsigned d = 0; d < 3; ++d) {
            Window &w = gDomain[d];
            if (!w.va || !(rd32(w.va, kRegEnable) & 1)) continue;
            Levels &l = gLevels[d];
            if (!ready[d]) {
                buildLevels(d);
                if (!l.count) continue;
                w.preKHz = (rd32(w.va, kRegDomainState) & 0xff) * kXoKHz;
                cur[d] = l.count - 1;
                setLevel(d, cur[d]);
                ready[d] = true;
            }
            unsigned want = l.count - 1;
            if (busy[d] < 900) {
                const uint64_t need = l.khz[cur[d]] * busy[d] * 125 / 100000;
                want = 0;
                while (want + 1 < l.count && l.khz[want] < need) ++want;
            }
            if (busy[d] >= 500 && cur[d] < l.count) {
                const uint32_t stateKHz = (rd32(w.va, kRegDomainState) & 0xff) * kXoKHz;
                volatile uint32_t *th = &native_cpufreq_throttle[d * 3];
                th[0] = th[0] + 1;
                if (stateKHz && stateKHz * 5 < l.khz[cur[d]] * 4) {
                    th[1] = th[1] + 1;
                    if (!th[2] || stateKHz / 1000 < th[2]) th[2] = stateKHz / 1000;
                }
            }
            if (framing && gWorkPct && busy[d] >= gWorkPct * 10 && want + 1 < l.count) {want = l.count - 1; raised = true;}
            if (framing)
                while (want + 1 < l.count && (uint64_t)l.khz[want] * 100 < (uint64_t)l.khz[l.count - 1] * gFramePct) ++want;
            if (d > 0) {
                quiet[d] = busy[d] < 100 ? quiet[d] + 1 : 0;
                if (boost) want = l.count - 1;
                else if (quiet[d] < 12 && !screenOff)     // nobody waits for the first frame of a burst with the screen off
                    while (want + 1 < l.count && l.khz[want] * 2 < l.khz[l.count - 1]) ++want;
            }
            const unsigned top = thermalTop(d);
            if (want > top) want = top;
            if (cur[d] > top) {   // too hot: at once, without the wait for quiet windows
                cur[d] = want; down[d] = 0; setLevel(d, want); ++changes[d];
            } else if (want > cur[d]) {
                cur[d] = want; down[d] = 0; setLevel(d, want); ++changes[d];
            } else if (want < cur[d]) {
                if (++down[d] >= 4) {cur[d] = want; down[d] = 0; setLevel(d, want); ++changes[d];}
            } else {
                down[d] = 0;
            }
            khzNs[d] += (uint64_t)l.khz[cur[d]] / 1000 * ns;
            busyNs[d] += busy[d] * ns / 10;
        }
        if (raised) amethyst_cpu_mix[2] = amethyst_cpu_mix[2] + 1;
        if (gL3Levels.count) {
            if (gL3Mode == 2) {
                uint32_t need = 0;
                for (unsigned d = 0; d < 3; ++d) {
                    const uint32_t khz = ready[d] ? amethyst_l3_need(d, gLevels[d].khz[cur[d]]) : 0;
                    if (khz > need) need = khz;
                }
                if (amethyst_l3_step(&gL3Levels, need) || gL3.voted < 0) {
                    wr32(gL3.va, kRegL3Vote, gL3Levels.at);
                    gL3.voted = (int)gL3Levels.at;
                    ++l3Changes;
                }
                l3VotedNs += (uint64_t)gL3Levels.khz[gL3Levels.at] / 1000 * ns;
            }
            l3RunNs += (uint64_t)(rd32(gL3.va, kRegDomainState) & 0xff) * kXoKHz / 1000 * ns;
        }
        if (gMemoryClock.va && !screenOff) {
            const uint32_t period = rd32(gMemoryClock.va, kRegMemoryPeriod), mhz = period ? 1000000u / period : 0;
            MemorySpeed &m = gMemorySpeed[framing ? 0 : 1];
            if (mhz) {
                if (!m.reads || mhz < m.low) m.low = mhz;
                if (mhz > m.high) m.high = mhz;
                m.sum += mhz; ++m.reads;
            }
        }
        IOLockUnlock(gLock);
        if (winNs >= 10000000000ull) {
            for (unsigned d = 0; d < 3; ++d) {
                native_cpufreq_gov[d * 3] = changes[d];
                native_cpufreq_gov[d * 3 + 1] = (uint32_t)(khzNs[d] / winNs);
                native_cpufreq_gov[d * 3 + 2] = (uint32_t)(busyNs[d] / winNs);
                changes[d] = 0; khzNs[d] = busyNs[d] = 0;
            }
            if (gL3Levels.count) {
                amethyst_l3_stats[6] = l3Changes;
                amethyst_l3_stats[7] = (uint32_t)(l3VotedNs / winNs);
                amethyst_l3_stats[8] = (uint32_t)(l3RunNs / winNs);
                amethyst_l3_stats[9] = rd32(gL3.va, kRegL3Vote);
                l3Changes = 0; l3VotedNs = l3RunNs = 0;
            }
            for (unsigned i = 0; i < 2; ++i) {
                MemorySpeed &m = gMemorySpeed[i];
                amethyst_l3_stats[10 + i * 3] = m.low;
                amethyst_l3_stats[11 + i * 3] = m.reads ? (uint32_t)(m.sum / m.reads) : 0;
                amethyst_l3_stats[12 + i * 3] = m.high;
                m = {};
            }
            winNs = 0;
        }
    }
}
}

extern "C" void sheng_cpufreq_poll(void) {
    if (!gMode || !gLock) return;
    IOLockLock(gLock);
    for (unsigned d = 0; d < 3; ++d) {
        Window &w = gDomain[d];
        bool wanted = gMode == 3 || (gMode == 2 && d == 0);
        if (w.va && wanted && w.voted < 0 && (rd32(w.va, kRegEnable) & 1)) voteDomain(d);
    }
    refreshRow();
    native_cpufreq_stage = 2;
    IOLockUnlock(gLock);
}

extern "C" void sheng_cpufreq_probe(void) {
    uint32_t rest = 0;
    nanoseconds_to_absolutetime(AMETHYST_BEAT_MS * 1000000ull, &gRestBeat);
    if (amethyst_chosen_u32("amethyst-loop-rest", &rest) && rest == 1 && gRestBeat) amethyst_rest_stats[0] = gRestOn = 1;
    if (amethyst_thermal_probe) amethyst_thermal_probe();   // also without this governor: the GPU's needs it
    unsigned mode = 0, capMHz = 0, minMHz = 0, boostMs = 1000, frameMs = 300, framePct = 60;
    PE_parse_boot_argn("sheng-cpufreq", &mode, sizeof(mode));
    PE_parse_boot_argn("sheng-cpufreq-cap", &capMHz, sizeof(capMHz));
    PE_parse_boot_argn("sheng-cpufreq-min", &minMHz, sizeof(minMHz));
    PE_parse_boot_argn("sheng-cpufreq-boost-ms", &boostMs, sizeof(boostMs));
    PE_parse_boot_argn("sheng-cpufreq-frame-ms", &frameMs, sizeof(frameMs));
    gBoostMs = boostMs;
    PE_parse_boot_argn("sheng-cpufreq-frame-pct", &framePct, sizeof(framePct));
    gFrameMs = frameMs;
    gFramePct = framePct > 100 ? 100 : framePct;
    gFloorKHz = minMHz * 1000;
    if (!mode || gLock) return;
    gLock = IOLockAlloc();
    if (!gLock) return;
    native_cpufreq_stage = 1;
    gCapKHz = capMHz * 1000;
    for (unsigned d = 0; d < 3; ++d) mapWindow(gDomain[d], kDomainBase[d]);
    if (amethyst_chosen_u32("amethyst-l3", &gL3Mode) && gL3Mode <= 2) {amethyst_l3_stats[0] = gL3Mode; l3Start();}
    else gL3Mode = 0;
    timerSlop();
    uint32_t work = 0;
    if (amethyst_chosen_u32("amethyst-work-top", &work) && work >= 20 && work <= 90) gWorkPct = work;
    gMode = mode;
    sheng_cpufreq_poll();
    if (mode >= 4) {
        thread_t thread = nullptr;
        if (kernel_thread_start(governorThread, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
    }
}

namespace {
// Only on the table this file knows (XNU's embedded one): anything else is left alone.
void timerSlop() {
    uint32_t limit = 0;
    if (!amethyst_chosen_u32("amethyst-timer-slop", &limit) || !limit || limit > 20) return;
    static const uint32_t kKnownMs[3] = {5, 20, 75}, kKnownShift[3] = {2, 1, uint32_t(-2)};
    uint64_t wanted, ns;
    clock_interval_to_absolutetime_interval(limit, kMillisecondScale, &wanted);
    bool same = true;
    for (unsigned i = 0; i < 3; ++i) {
        absolutetime_to_nanoseconds(tcoal_prio_params.qosMax[i + 1], &ns);
        amethyst_timer_slop[i + 2] = uint32_t(ns / 1000);
        same = same && (ns + 500000) / 1000000 == kKnownMs[i] && tcoal_prio_params.qosShift[i + 1] == kKnownShift[i];
    }
    if (!same) {amethyst_timer_slop[1] = 1; return;}
    for (unsigned i = 0; i < 3; ++i) if (kKnownMs[i] > limit) __atomic_store_n(&tcoal_prio_params.qosMax[i + 1], wanted, __ATOMIC_RELAXED);
    amethyst_timer_slop[0] = limit;
}
}

namespace {
// Called from the governor until it answers true. Changes one pair only: the one that is closed for every kind of thread in the matrix of
// native-d94-edge-matrix.patch, which is fast cores to small cores. Any other matrix is left alone.
bool edgeSpill() {
    constexpr unsigned kBuckets = 6, kPsets = 2;   // TH_BUCKET_SCHED_MAX
    if (!armcpu_cpu_init_completed) {amethyst_cpu_mix[1] = 1; return false;}
    amethyst_cpu_mix[1] = 2;
    if (sched_num_psets != kPsets) return true;
    EdgeConfig m[kPsets * kPsets * kBuckets] = {};
    bool all[kPsets * kPsets * kBuckets], change[kPsets * kPsets * kBuckets] = {};
    for (bool &a : all) a = true;
    sched_edge_matrix_get(m, all, 0, kPsets);
    unsigned closed = 0, from = 0;
    for (unsigned way = 1; way <= 2; ++way) {   // 0 to 1, 1 to 0
        bool none = true;
        for (unsigned b = 0; b < kBuckets; ++b) none = none && !m[way * kBuckets + b].migrate && !m[way * kBuckets + b].steal;
        if (none) {++closed; from = way;}
    }
    if (closed != 1 || !m[(3 - from) * kBuckets].steal) return true;
    for (unsigned b = 0; b < kBuckets; ++b) {
        EdgeConfig &e = m[from * kBuckets + b];
        e.packed = 0; e.migrate = 1; e.steal = 1; e.weight = 64;   // XNU's weighted_spill
        change[from * kBuckets + b] = true;
    }
    sched_edge_matrix_set(m, change, 0, kPsets);
    amethyst_cpu_mix[1] = 0;
    amethyst_cpu_mix[0] = 1;
    return true;
}
}
