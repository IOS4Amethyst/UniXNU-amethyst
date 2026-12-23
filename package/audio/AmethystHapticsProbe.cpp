// SPDX-License-Identifier: BSD-2-Clause-Patent
// amethyst: the vibration motor as iOS's Actuator. NativeIOA2Audio publishes an Actuator endpoint next to the Speaker when the board gives
// it actuator operations; this file is those operations (amethyst_haptics_ops) for the AW8697 / AW86927 / SIH6887 on QUPv3 SE7.
//
//   amethyst-haptics=1   offer the Actuator; its start (run by the audio driver's publish, so amethyst-audio must publish too) brings
//                        the part up: SE7's clocks and pins, a reset pulse, identification, the DT's settings and the waveform library
//                        aw8697_haptic.bin from the GPU add-on (the phone's /vendor/firmware copy, added with addon-trustcache.py addfiles)
//   amethyst-haptics=3   the same, then a test without iOS once the library is in and again 60 s after boot: two 600 ms vibrations at the
//                        stock full level and three clicks
//
// The endpoint's tick reduces what iOS writes into a 7-bit envelope and calls enqueue_sample per bucket from a thread call. That call
// only stores the amplitude and wakes this file's thread; the thread does the I2C: the long wave looping (AmethystHaptics.c), its gain
// following the envelope, stopped when the envelope falls to zero, when samples stop for kIdleMs or when the endpoint stops. On the
// AW86927 a start at kClickFrom or more plays the stock click first (18 ms, boosted), since the long wave alone builds up too slowly for a
// tap. The thread also measures the motor at the start and publishes the service iOS waits for (AmethystHapticsReady.cpp).
//
// Hardware (stock dtbo, amethyst-haptics.dtsi and the TLMM pin groups; gcc-volcano.c): SE7 is QUPv3 wrapper 1's SE0 at 0x880000, I2C on
// gpio32/33 (function 1); reset gpio125 (active low), interrupt gpio124 (unused: the state register is polled).
// The engine takes commands only through the GPI DMA (qcom,shared; FIFO interface disabled), so the bus runs in software on the two pins
// (SoftI2c.h) unless the FIFO turns out to be usable. Clocks (the FIFO only): GPLL0, wrapper
// 1's core, ahb and core_2x votes (0x52010 bits 0-3) and s0 (bit 4); s0's branch halt 0x1e004, its DFS clock source 0x1e010.
//
// Boot log: [haptics] reads amethyst_haptics_stats, [haptics-diag] amethyst_haptics_diag (BootLog.c).

#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <libkern/c++/OSSharedPtr.h>
#include <kern/thread.h>
#include <kern/clock.h>
#include <mach/kmod.h>
#include <pexpert/pexpert.h>
#include <string.h>
extern "C" {
#include "GeniI2c.h"
#include "SoftI2c.h"
#include "AmethystHaptics.h"
#include "NativeIOA2Audio.h"
}
#include "BoardClasses.h"

extern kmod_info_t g_kernel_kmod_info;
extern "C" void amethyst_haptics_ready_static_init(void) __asm__("__GLOBAL__sub_I_AmethystHapticsReady.cpp");
extern "C" bool amethyst_haptics_ready_publish(void);

extern "C" int asteroids_modem_file(const char *path, uint8_t **data, size_t *size) __attribute__((weak_import));

// [0] stage (negative: the step that failed), [1] part (HAP_*), [2] its id, [3] library bytes in RAM (negative: -HAP_ERR_*, -10 no add-on
// file, -11 bad checksum), [4] loops started, [5] envelope samples, [6] last gain, [7] bus failures << 16 | standby timeouts.
extern "C" {volatile int32_t amethyst_haptics_stats[8];}
// The motor and what iOS does with it: [0] f0 | f0 while driven << 16 (0.1 Hz; 0 no back-EMF seen), [1] coil resistance (mohm), [2] battery
// (mV) | trim << 16, [3] result of the measurement (0, or -HAP_ERR_*), then the part's registers (global state << 24 | SYSST << 16 |
// SYSST2 << 8 | SYSINT) [4] in the middle of the last test vibration, [5] during its last click, [6] after it; [7] tests done, [8] clicks
// started, [9] the ready service (1 published, -1 class not registered, -2 not published), [10] Actuator starts by iOS, [11] envelope
// buckets, [12] the largest sample iOS wrote.
extern "C" {volatile int32_t amethyst_haptics_diag[13];}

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
constexpr uint32_t kClickFrom = 40;    // of 127: an envelope that starts at least this strong starts with a click
constexpr uint64_t kClickMs = 30;      // the click lasts 18 ms, plus the part's start and stop
constexpr uint64_t kVbatEveryMs = 60000, kSecondTestMs = 60000;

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
    bool soft;                // the bus runs in software on the pins
    uint32_t rx;              // the last read, first byte in bits 7:0
    int softError;            // SoftI2c* of the last failed transfer
    Hap hap;
    uint32_t mode, busFailures;
    bool ready;
    IOLock *lock;
    // From the endpoint's thread call: the latest amplitude, when it came, and the cancel latch.
    volatile uint32_t amplitude, cancelled, wake;
    volatile uint64_t lastSampleMs;
};
Haptics gHap;

// ---- SE7's bus on its pins: a TLMM pin set to GPIO with its output level 0 pulls the line down while its output is enabled (bit 9) and
// releases it to the pull-up otherwise ----
constexpr uint32_t kPinRelease = 3u, kPinPull = 3u | 1u << 9;   // GPIO, pull-up, 2 mA
void pinDrive(unsigned i, int low) {wr32(gHap.pins[i].va, 0, low ? kPinPull : kPinRelease);}
void softScl(void *, int low) {pinDrive(1, low);}
void softSda(void *, int low) {pinDrive(0, low);}
int softSclLevel(void *) {return (int)(rd32(gHap.pins[1].va, 4) & 1u);}
int softSdaLevel(void *) {return (int)(rd32(gHap.pins[0].va, 4) & 1u);}
void softHalf(void *) {IODelay(2);}
const SoftI2c kSoft = {softScl, softSda, softSclLevel, softSdaLevel, softHalf, nullptr};

// ---- SE7's bus, polled as the audio probe does its amplifiers' ----
bool transfer(uint8_t address, const uint8_t *bytes, uint32_t length, uint32_t readLength) {
    if (gHap.soft) {
        gHap.softError = soft_i2c_transfer(&kSoft, address, bytes, length, readLength, &gHap.rx);
        if (gHap.softError) gHap.busFailures++;
        return !gHap.softError;
    }
    GeniI2c &g = gHap.bus;
    g.address = address;
    const int started = readLength ? geni_i2c_start_read_bytes(&g, bytes, length, readLength) : geni_i2c_start_write_bytes(&g, bytes, length);
    if (started) {gHap.busFailures++; return false;}
    for (int stageLeft = 3; stageLeft > 0; ) {
        for (unsigned i = 0; i < 1000; ++i) {
            const int r = geni_i2c_poll(&g);
            if (r == GeniDone) {gHap.rx = g.rx; return true;}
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
    *value = (uint8_t)(gHap.rx & 0xff);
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

bool setupSoftBus() {
    for (unsigned i = 0; i < 2; ++i) {
        wr32(gHap.pins[i].va, 4, 0);               // output level low; only the enable bit moves from here on
        wr32(gHap.pins[i].va, 0, kPinRelease);
    }
    gHap.soft = true;
    gHap.softError = soft_i2c_prepare(&kSoft);
    return gHap.softError == 0;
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

// ---- the thread ----
void reportMotor() {
    amethyst_haptics_diag[0] = (int32_t)((uint32_t)gHap.hap.cont_f0 << 16 | gHap.hap.f0);
    amethyst_haptics_diag[1] = (int32_t)gHap.hap.coil_mohm;
    amethyst_haptics_diag[2] = (int32_t)((uint32_t)gHap.hap.trim << 16 | gHap.hap.vbat_mv);
    if (const NativeIOA2SharedState *s = native_ioa2_audio_state()) {
        amethyst_haptics_diag[10] = (int32_t)__atomic_load_n(&s->actuator_starts, __ATOMIC_RELAXED);
        amethyst_haptics_diag[11] = (int32_t)__atomic_load_n(&s->actuator_envelopes, __ATOMIC_RELAXED);
        amethyst_haptics_diag[12] = (int32_t)__atomic_load_n(&s->actuator_peak, __ATOMIC_RELAXED);
    }
}
int32_t partState() {
    HapState s;
    if (hap_state(&kBus, &gHap.hap, &s)) return -1;
    return (int32_t)((uint32_t)s.glb << 24 | (uint32_t)s.sysst << 16 | (uint32_t)s.sysst2 << 8 | s.sysint);
}
bool play(uint8_t gain) {
    if (hap_play(&kBus, &gHap.hap, gain)) return false;
    amethyst_haptics_stats[4] = amethyst_haptics_stats[4] + 1;
    return true;
}
bool click(uint8_t gain) {
    if (gHap.hap.family != HAP_AW86927 || hap_click(&kBus, &gHap.hap, gain)) return false;
    amethyst_haptics_diag[8] = amethyst_haptics_diag[8] + 1;
    return true;
}
void test() {
    partState();                      // clears the latched interrupts
    for (int i = 0; i < 2; ++i) {
        play(HAP_GAIN_FULL);
        IOSleep(300);
        amethyst_haptics_diag[4] = partState();
        IOSleep(300);
        hap_stop(&kBus, &gHap.hap);
        IOSleep(300);
    }
    for (int i = 0; i < 3; ++i) {
        if (!click(HAP_GAIN_FULL)) break;
        IOSleep(8);
        amethyst_haptics_diag[5] = partState();
        IOSleep(150);
    }
    hap_stop(&kBus, &gHap.hap);
    amethyst_haptics_diag[6] = partState();
    amethyst_haptics_diag[7] = amethyst_haptics_diag[7] + 1;
}
void publishReady() {
    if (OSKextRegisterBoardClasses(g_kernel_kmod_info.name, amethyst_haptics_ready_static_init)) {amethyst_haptics_diag[9] = -1; return;}
    amethyst_haptics_diag[9] = amethyst_haptics_ready_publish() ? 1 : -2;
}

// Measures the motor, tells iOS it is there, then follows the envelope.
void worker(void *, wait_result_t) {
    thread_set_thread_name(current_thread(), "amethyst-haptics");
    if (hap_calibrate(&kBus, &gHap.hap)) {
        amethyst_haptics_diag[3] = -gHap.hap.error;
        hap_stop(&kBus, &gHap.hap);
        hap_init(&kBus, &gHap.hap);   // the settings a broken measurement left
    }
    reportMotor();
    publishReady();
    if (gHap.mode & 2) test();
    uint64_t lastGainMs = 0, lastVbatMs = nowMs(), clickMs = 0;
    bool armed = true, tested = !(gHap.mode & 2);
    for (;;) {
        IOLockLock(gHap.lock);
        if (!__atomic_exchange_n(&gHap.wake, 0u, __ATOMIC_ACQ_REL)) {
            uint64_t deadline;
            clock_interval_to_deadline(gHap.hap.playing || clickMs ? (uint32_t)kGainEveryMs : 1000u, kMillisecondScale, &deadline);
            IOLockSleepDeadline(gHap.lock, (void *)&gHap.wake, deadline, THREAD_UNINT);
            __atomic_store_n(&gHap.wake, 0u, __ATOMIC_RELEASE);
        }
        IOLockUnlock(gHap.lock);
        const uint64_t now = nowMs();
        const uint32_t amp = __atomic_load_n(&gHap.amplitude, __ATOMIC_ACQUIRE);
        const bool stale = now - __atomic_load_n(&gHap.lastSampleMs, __ATOMIC_ACQUIRE) > kIdleMs;
        const bool want = amp && !stale && !__atomic_load_n(&gHap.cancelled, __ATOMIC_ACQUIRE);
        const uint8_t gain = hap_gain((uint8_t)amp);
        if (clickMs && now - clickMs < kClickMs) {   // a click ends by itself; what follows waits for it
            if (!want) armed = true;
            continue;
        }
        if (clickMs) {clickMs = 0; hap_stop(&kBus, &gHap.hap);}
        if (want && !gHap.hap.playing) {
            if (armed && amp >= kClickFrom && click(gain)) clickMs = now;
            else play(gain);
            armed = false;
            lastGainMs = now;
        } else if (want && gain != gHap.hap.gain && now - lastGainMs >= kGainEveryMs) {
            hap_set_gain(&kBus, &gHap.hap, gain);
            lastGainMs = now;
        } else if (!want) {
            armed = true;
            if (gHap.hap.playing) hap_stop(&kBus, &gHap.hap);
            else if (!tested && now >= kSecondTestMs) {tested = true; test();}
            else if (now - lastVbatMs >= kVbatEveryMs) {lastVbatMs = now; hap_read_vbat(&kBus, &gHap.hap);}
        }
        report();
        reportMotor();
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
    const bool clocks = setupClocks();
    stage(20);
    if (!setupPins()) {fail(30); return -1;}
    if (!(clocks && setupBus()) && !setupSoftBus()) {report(); fail(31); return -1;}
    stage(40);
    // awinic_parse_chipid and sih688x_probe read the id up to 5 times, 2-2.5 ms apart, after the reset pulse; four times as many here (the
    // amplifiers NACKed four transfers, 20 ms, after theirs).
    bool found = false;
    for (int i = 0; i < 20 && !found; ++i) {
        found = hap_identify(&kBus, &gHap.hap) == 0;
        if (!found) IOSleep(3);
    }
    if (!found) {report(); amethyst_haptics_stats[3] = gHap.softError; fail(40); return -1;}
    if (hap_init(&kBus, &gHap.hap)) {report(); fail(41); return -1;}
    stage(50);
    if (!loadLibrary()) {report(); fail(50); return -1;}
    stage(60);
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
