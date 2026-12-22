// SPDX-License-Identifier: BSD-2-Clause-Patent
// amethyst: the vibration motor as iOS's Actuator. NativeIOA2Audio publishes an Actuator endpoint next to the Speaker when the board gives
// it actuator operations; this file is those operations (amethyst_haptics_ops) for the AW8697 / AW86927 / SIH6887 on QUPv3 SE7.
//
//   amethyst-haptics=1   offer the Actuator; its start (run by the audio driver's publish, so amethyst-audio must publish too) brings
//                        the part up: SE7's clocks and pins, a reset pulse, identification, the DT's settings and the waveform library
//                        aw8697_haptic.bin from the GPU add-on (the phone's /vendor/firmware copy, added with addon-trustcache.py addfiles)
//   amethyst-haptics=3   the same, then a 200 ms buzz at half strength once the library is in, to check the motor without iOS
//
// The endpoint's tick reduces what iOS writes into a 7-bit envelope and calls enqueue_sample per bucket from a thread call. That call
// only stores the amplitude and wakes this file's thread; the thread does the I2C: the long wave looping (AmethystHaptics.c), its gain
// following the envelope, stopped when the envelope falls to zero, when samples stop for kIdleMs or when the endpoint stops.
//
// Hardware (stock dtbo, amethyst-haptics.dtsi and the TLMM pin groups; gcc-volcano.c): SE7 is QUPv3 wrapper 1's SE0 at 0x880000, I2C on
// gpio32/33 (function 1); reset gpio125 (active low), interrupt gpio124 (unused: the state register is polled). Clocks: GPLL0, wrapper
// 1's core, ahb and core_2x votes (0x52010 bits 0-3) and s0 (bit 4); s0's branch halt 0x1e004, its DFS clock source 0x1e010.
//
// Boot log: [haptics] reads amethyst_haptics_stats (BootLog.c).

#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <libkern/c++/OSSharedPtr.h>
#include <kern/thread.h>
#include <kern/clock.h>
#include <pexpert/pexpert.h>
#include <string.h>
extern "C" {
#include "GeniI2c.h"
#include "AmethystHaptics.h"
#include "NativeIOA2Audio.h"
}

extern "C" int asteroids_modem_file(const char *path, uint8_t **data, size_t *size) __attribute__((weak_import));

// [0] stage (negative: the step that failed), [1] part (HAP_*), [2] its id, [3] library bytes in RAM (negative: -HAP_ERR_*, -10 no add-on
// file, -11 bad checksum), [4] loops started, [5] envelope samples, [6] last gain, [7] bus failures << 16 | standby timeouts.
extern "C" {volatile int32_t amethyst_haptics_stats[8];}

namespace {
constexpr uint64_t kGcc = 0x00100000ULL, kTlmm = 0x0f100000ULL, kSe = 0x00880000ULL;
constexpr uint32_t kGpll0Mode = 0x0, kGpll0Vote = 0x52020, kVote = 0x52010, kVoteBits = 0xfu | 1u << 4;
constexpr uint32_t kHalts[] = {0x23158, 0x23154, 0x23150, 0x23168, 0x1e004};
constexpr uint32_t kRcg = 0x1e010, kRcgPerfCfg = 0x1c, kDfsLevels = 8, kCbcrOff = 1u << 31;
constexpr unsigned kI2cPins[] = {32, 33}, kResetPin = 125;
// GENI I2C at 400 kHz from 19.2 MHz (i2c-qcom-geni.c): divider 2, high 5, low 11, cycle 22.
constexpr uint32_t kSclCounters = 5u << 20 | 11u << 10 | 22u, kClkCfg = 2u << 4 | 1u;
constexpr uint64_t kIdleMs = 40;       // no envelope for this long: stop
constexpr uint64_t kGainEveryMs = 8;   // at most one gain write per bucket

struct Region {OSSharedPtr<IOMemoryMap> keep; uintptr_t va = 0;};
bool mapRegion(uint64_t phys, uint64_t length, Region &region) {
    IODeviceMemory *memory = IODeviceMemory::withRange(phys, length);
    if (!memory) return false;
    region.keep = OSSharedPtr<IOMemoryMap>(memory->map(kIOMapAnywhere | kIOMapInhibitCache), OSNoRetain);
    memory->release();
    region.va = region.keep ? static_cast<uintptr_t>(region.keep->getVirtualAddress()) : 0;
    return region.va != 0;
}
uint32_t rd32(uintptr_t base, uint32_t reg) {return *reinterpret_cast<volatile uint32_t *>(base + reg);}
void wr32(uintptr_t base, uint32_t reg, uint32_t value) {
    *reinterpret_cast<volatile uint32_t *>(base + reg) = value;
    __asm__ volatile("dsb sy" ::: "memory");
}
uint32_t ioRd(void *ctx, uint32_t reg) {return rd32(reinterpret_cast<uintptr_t>(ctx), reg);}
void ioWr(void *ctx, uint32_t reg, uint32_t value) {wr32(reinterpret_cast<uintptr_t>(ctx), reg, value);}
uint64_t nowMs() {uint64_t ns; absolutetime_to_nanoseconds(mach_absolute_time(), &ns); return ns / 1000000;}
void stage(int s) {amethyst_haptics_stats[0] = s;}
void fail(int s) {amethyst_haptics_stats[0] = -s;}

struct Haptics {
    Region gccLow, gcc1e, gcc23, gccVote, se, pins[3];
    GeniI2c bus;
    Hap hap;
    uint32_t mode, busFailures;
    bool ready;
    IOLock *lock;
    // From the endpoint's thread call: the latest amplitude, when it came, and the cancel latch.
    volatile uint32_t amplitude, cancelled, wake;
    volatile uint64_t lastSampleMs;
};
Haptics gHap;

// ---- SE7's bus, polled as the audio probe does its amplifiers' ----
bool transfer(uint8_t address, const uint8_t *bytes, uint32_t length, uint32_t readLength) {
    GeniI2c &g = gHap.bus;
    g.address = address;
    const int started = readLength ? geni_i2c_start_read_bytes(&g, bytes, length, readLength) : geni_i2c_start_write_bytes(&g, bytes, length);
    if (started) {gHap.busFailures++; return false;}
    for (int stageLeft = 3; stageLeft > 0; ) {
        for (unsigned i = 0; i < 1000; ++i) {
            const int r = geni_i2c_poll(&g);
            if (r == GeniDone) return true;
            if (r == GeniFailed) {gHap.busFailures++; return false;}
            IODelay(20);
        }
        if (geni_i2c_timeout(&g) != GeniPending) break;
        --stageLeft;
    }
    gHap.busFailures++;
    return false;
}
// Stock (aw_haptic.h AW_I2C_RETRIES, AW_I2C_RETRY_DELAY): each transfer is tried twice, 2 ms apart.
template <typename F> bool retried(F once) {
    for (int i = 0; i < 2; ++i) {
        if (once()) return true;
        IOSleep(2);
    }
    return false;
}
int busRead8(void *, uint8_t address, uint8_t reg, uint8_t *value) {
    if (!retried([&] {return transfer(address, &reg, 1, 1);})) return -1;
    *value = (uint8_t)(gHap.bus.rx & 0xff);
    return 0;
}
int busWrite(void *, uint8_t address, const uint8_t *bytes, uint32_t length) {
    return retried([&] {return transfer(address, bytes, length, 0);}) ? 0 : -1;
}
void busSleep(void *, uint32_t ms) {IOSleep(ms);}
const HapBus kBus = {busRead8, busWrite, busSleep, nullptr};

void report() {
    amethyst_haptics_stats[1] = gHap.hap.family;
    amethyst_haptics_stats[2] = gHap.hap.id;
    amethyst_haptics_stats[6] = gHap.hap.gain;
    amethyst_haptics_stats[7] = (int32_t)((gHap.busFailures & 0xffff) << 16 | (gHap.hap.standby_timeouts & 0xffff));
}

bool setupClocks() {
    if (!mapRegion(kGcc, 0x1000, gHap.gccLow) || !mapRegion(kGcc + 0x1e000, 0x1000, gHap.gcc1e) ||
        !mapRegion(kGcc + 0x23000, 0x1000, gHap.gcc23) || !mapRegion(kGcc + 0x52000, 0x1000, gHap.gccVote)) return false;
    wr32(gHap.gccVote.va, kGpll0Vote & 0xfff, rd32(gHap.gccVote.va, kGpll0Vote & 0xfff) | 1u);
    for (unsigned i = 0; i < 10000 && !(rd32(gHap.gccLow.va, kGpll0Mode) & (1u << 31)); ++i) IODelay(10);
    wr32(gHap.gccVote.va, kVote & 0xfff, rd32(gHap.gccVote.va, kVote & 0xfff) | kVoteBits);
    bool ok = false;
    for (unsigned i = 0; i < 2000 && !ok; ++i) {
        ok = true;
        for (uint32_t reg : kHalts) {
            const uint32_t v = rd32((reg >> 12) == 0x1e ? gHap.gcc1e.va : gHap.gcc23.va, reg & 0xfff);
            if ((v & kCbcrOff) && !(v & 2u)) ok = false;
        }
        if (!ok) IODelay(10);
    }
    return ok;
}

bool setupPins() {
    for (unsigned i = 0; i < 2; ++i) {
        if (!mapRegion(kTlmm + kI2cPins[i] * 0x1000ull, 0x1000, gHap.pins[i])) return false;
        wr32(gHap.pins[i].va, 0, 1u << 2 | 0u << 6 | 3u);   // function 1, 2 mA, pull-up
    }
    if (!mapRegion(kTlmm + kResetPin * 0x1000ull, 0x1000, gHap.pins[2])) return false;
    const uintptr_t reset = gHap.pins[2].va;
    wr32(reset, 4, 0);
    wr32(reset, 0, 1u << 9);      // GPIO, output low, 2 mA (awinic_hw_reset: low 5 ms, high, 8 ms)
    IOSleep(5);
    wr32(reset, 4, 1u << 1);
    IOSleep(8);
    return true;
}

unsigned tcxoLevel(uintptr_t rcg) {
    for (unsigned l = 0; l < kDfsLevels; ++l) {
        const uint32_t cfg = rd32(rcg, kRcgPerfCfg + 4 * l);
        if (((cfg >> 8) & 7) == 0 && ((cfg >> 12) & 3) == 0 && (cfg & 0x1f) <= 1) return l;
    }
    return 0xff;
}

bool setupBus() {
    if (!mapRegion(kSe, 0x4000, gHap.se)) return false;
    const uintptr_t se = gHap.se.va;
    if (((rd32(se, GENI_FW_REVISION) >> 8) & 0xff) != GENI_PROTO_I2C) return false;
    if (!(rd32(se, GENI_CLK_CFG) & 1u) || !rd32(se, GENI_SCL_COUNTERS)) {
        const unsigned level = tcxoLevel(gHap.gcc1e.va + (kRcg & 0xfff));
        if (level == 0xff) return false;
        wr32(se, 0x28, rd32(se, 0x28) | 0x7fu);
        wr32(se, 0xe30, rd32(se, 0xe30) | 0xfu);
        wr32(se, 0x24, 0x7fu);
        wr32(se, 0x20, 1u);
        wr32(se, 0xe18, 0);
        wr32(se, 0x7c, level);
        wr32(se, GENI_CLK_CFG, kClkCfg);
        wr32(se, GENI_SCL_COUNTERS, kSclCounters);
    }
    const GeniIo io = {ioRd, ioWr, reinterpret_cast<void *>(se)};
    uint32_t config = 0;
    return geni_i2c_prepare(&gHap.bus, &io, HAP_ADDRESS_AW, &config) == 0;
}

bool loadLibrary() {
    uint8_t *data = nullptr;
    size_t size = 0;
    if (!asteroids_modem_file || asteroids_modem_file("aw8697_haptic.bin", &data, &size) || !data) {amethyst_haptics_stats[3] = -10; return false;}
    bool ok = false;
    if (hap_ram_valid(data, size)) amethyst_haptics_stats[3] = -11;
    else if (hap_load_ram(&kBus, &gHap.hap, data, size)) amethyst_haptics_stats[3] = -gHap.hap.error;
    else {amethyst_haptics_stats[3] = (int32_t)gHap.hap.ram_bytes; ok = true;}
    IOFreeData(data, size);
    return ok;
}

// The worker: follows the envelope.
void worker(void *, wait_result_t) {
    thread_set_thread_name(current_thread(), "amethyst-haptics");
    uint64_t lastGainMs = 0;
    for (;;) {
        IOLockLock(gHap.lock);
        if (!__atomic_exchange_n(&gHap.wake, 0u, __ATOMIC_ACQ_REL)) {
            uint64_t deadline;
            clock_interval_to_deadline(gHap.hap.playing ? (uint32_t)kGainEveryMs : 1000u, kMillisecondScale, &deadline);
            IOLockSleepDeadline(gHap.lock, (void *)&gHap.wake, deadline, THREAD_UNINT);
            __atomic_store_n(&gHap.wake, 0u, __ATOMIC_RELEASE);
        }
        IOLockUnlock(gHap.lock);
        const uint64_t now = nowMs();
        const uint32_t amp = __atomic_load_n(&gHap.amplitude, __ATOMIC_ACQUIRE);
        const bool stale = now - __atomic_load_n(&gHap.lastSampleMs, __ATOMIC_ACQUIRE) > kIdleMs;
        const bool want = amp && !stale && !__atomic_load_n(&gHap.cancelled, __ATOMIC_ACQUIRE);
        const uint8_t gain = hap_gain((uint8_t)amp);
        if (want && !gHap.hap.playing) {
            if (!hap_play(&kBus, &gHap.hap, gain)) amethyst_haptics_stats[4] = amethyst_haptics_stats[4] + 1;
            lastGainMs = now;
        } else if (want && gain != gHap.hap.gain && now - lastGainMs >= kGainEveryMs) {
            hap_set_gain(&kBus, &gHap.hap, gain);
            lastGainMs = now;
        } else if (!want && gHap.hap.playing) {
            hap_stop(&kBus, &gHap.hap);
        }
        report();
    }
}

void wake() {
    __atomic_store_n(&gHap.wake, 1u, __ATOMIC_RELEASE);
    IOLockWakeup(gHap.lock, (void *)&gHap.wake, false);
}

// ---- the operations ----
int opStart(void *) {
    if (gHap.ready) return 0;
    stage(10);
    gHap.lock = IOLockAlloc();
    if (!gHap.lock) {fail(10); return -1;}
    if (!setupClocks()) {fail(20); return -1;}
    stage(20);
    if (!setupPins()) {fail(30); return -1;}
    if (!setupBus()) {fail(31); return -1;}
    stage(40);
    // awinic_parse_chipid and sih688x_probe read the id up to 5 times, 2-2.5 ms apart, after the reset pulse; four times as many here (the
    // amplifiers NACKed four transfers, 20 ms, after theirs).
    bool found = false;
    for (int i = 0; i < 20 && !found; ++i) {
        found = hap_identify(&kBus, &gHap.hap) == 0;
        if (!found) IOSleep(3);
    }
    if (!found) {report(); fail(40); return -1;}
    if (hap_init(&kBus, &gHap.hap)) {report(); fail(41); return -1;}
    stage(50);
    if (!loadLibrary()) {report(); fail(50); return -1;}
    stage(60);
    if (gHap.mode & 2) {
        if (!hap_play(&kBus, &gHap.hap, HAP_GAIN_FULL / 2)) amethyst_haptics_stats[4] = amethyst_haptics_stats[4] + 1;
        IOSleep(200);
        hap_stop(&kBus, &gHap.hap);
    }
    report();
    thread_t thread;
    if (kernel_thread_start(worker, nullptr, &thread) != KERN_SUCCESS) {fail(61); return -1;}
    thread_deallocate(thread);
    gHap.ready = true;
    stage(70);
    return 0;
}
void opResetCancel(void *) {__atomic_store_n(&gHap.cancelled, 0u, __ATOMIC_RELEASE);}
// Thread call context: store and wake, no bus.
void opSample(void *, uint8_t amplitude) {
    const uint32_t before = __atomic_exchange_n(&gHap.amplitude, (uint32_t)amplitude, __ATOMIC_ACQ_REL);
    __atomic_store_n(&gHap.lastSampleMs, nowMs(), __ATOMIC_RELEASE);
    amethyst_haptics_stats[5] = amethyst_haptics_stats[5] + 1;
    if ((before == 0) != (amplitude == 0) || (amplitude && !gHap.hap.playing)) wake();
}
void opCancel(void *) {
    __atomic_store_n(&gHap.cancelled, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&gHap.amplitude, 0u, __ATOMIC_RELEASE);
    if (gHap.ready) wake();
}
const NativeIOA2ActuatorOps kOps = {nullptr, opStart, opResetCancel, opSample, opCancel};
}  // namespace

extern "C" const NativeIOA2ActuatorOps *amethyst_haptics_ops(void) {
    static bool parsed;
    if (!parsed) {
        parsed = true;
        uint32_t mode = 0;
        if (PE_parse_boot_argn("amethyst-haptics", &mode, sizeof mode) && mode && mode <= 3) {gHap.mode = mode; amethyst_haptics_stats[0] = 1;}
    }
    return gHap.mode ? &kOps : nullptr;
}
