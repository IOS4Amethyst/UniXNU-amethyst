// SPDX-License-Identifier: BSD-2-Clause-Patent
// Reads the SoC's temperature sensors and publishes limits for the CPU and GPU governors. On by default because it cannot write: the
// sensor windows are mapped read only (kIOMapReadOnly, so a store would fault), nothing here stores to them, and no interrupt is taken.
// The registers are the ones Linux's tsens driver reads on this phone. Limits only lower a maximum (AmethystThermalPolicy.h has the sensor map and trip points).
//   thermal=0  off: no reads and no limits    thermal=1  read and log only    thermal=2  read, log and limit (default)
// If the sensors do not map, are not version 2, are disabled or give no valid value for 300 ms, or the samples stop for 1 s, the
// governors use a lower fixed maximum instead (GPU 763 MHz, CPU 75 %).
// After UniXNU-sheng package/ThermalProbe.cpp (57c1065, same licence); the SM7635 has two controllers and other addresses and zones.
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <kern/thread.h>
#include <mach/mach_time.h>
#include <pexpert/pexpert.h>
#include "AmethystRest.h"
#include "AmethystThermalPolicy.h"

extern "C" {
// [0] mode, [1..3] limits for the E cores, the P cores and the GPU (steps, or AMT_BLIND), [4] time of the last sample (ms, wraps),
// [5] samples, [6] sensors without a valid value in the last one, [7] window that did not map or controller refused (0 none).
volatile uint32_t amethyst_thermal_limits[8] = {AMT_UNSET, AMT_BLIND, AMT_BLIND, AMT_BLIND, 0, 0, 0, 0};
void amethyst_thermal_probe(void);
unsigned amethyst_thermal_row(unsigned index, char *row, unsigned size);
extern volatile int32_t native_battery_stats[16] __attribute__((weak_import));   // [0] 4 = running, [4] hundredths of a degree
}

namespace {
volatile const uint32_t *gTm[AMT_CONTROLLERS];
volatile int32_t gMc[AMT_CONTROLLERS][AMT_SENSORS], gNow[AMT_GROUPS], gPeak[AMT_GROUPS];
volatile uint32_t gHits[3], gBlindMs[3], gComfort;
bool gComfortOn = true;   // /chosen amethyst-comfort = 0 leaves only the silicon limits
uint32_t gVersion[AMT_CONTROLLERS], gCtrl[AMT_CONTROLLERS];

uint32_t nowMs() {
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return static_cast<uint32_t>(ns / 1000000);
}
volatile const uint32_t *mapReadOnly(uint64_t base) {
    IODeviceMemory *memory = IODeviceMemory::withRange(base, 0x200);
    IOMemoryMap *map = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache | kIOMapReadOnly) : nullptr;   // kept for good
    if (memory) memory->release();
    return map ? reinterpret_cast<volatile const uint32_t *>(map->getVirtualAddress()) : nullptr;
}
// A sensor that has worked and then gives no value keeps its last one for this long; after that its whole group counts as blind, since the
// part it watched may be the hot one. A sensor that never gave a value is left out.
constexpr uint32_t kSensorHoldMs = 300;
int32_t gLastMc[AMT_CONTROLLERS][AMT_SENSORS];
uint32_t gLastAt[AMT_CONTROLLERS][AMT_SENSORS];
bool gWorked[AMT_CONTROLLERS][AMT_SENSORS];
bool gLost[AMT_GROUPS];     // one of the group's working sensors is gone: the limits follow the others, and the group counts as blind
void sample() {
    const uint32_t at = nowMs();
    bool lost[AMT_GROUPS] = {};
    int32_t now[AMT_GROUPS];
    uint32_t invalid = 0;
    for (int32_t &g : now) g = AMT_NONE;
    for (unsigned c = 0; c < AMT_CONTROLLERS; ++c)
        for (unsigned s = 0; s < AMT_COUNT(c); ++s) {
            int32_t mc = AMT_NONE;
            for (unsigned i = 0; gTm[c] && i < 3 && mc == AMT_NONE; ++i) mc = amt_decode(gTm[c][(AMT_TM_STATUS + 4 * s) / 4]);
            gMc[c][s] = mc;
            if (mc == AMT_NONE) {
                ++invalid;
                if (!gWorked[c][s]) continue;
                if (at - gLastAt[c][s] > kSensorHoldMs) {lost[amt_group(c, s)] = true; continue;}
                mc = gLastMc[c][s];
            } else {
                gWorked[c][s] = true;
                gLastMc[c][s] = mc;
                gLastAt[c][s] = at;
            }
            int32_t &g = now[amt_group(c, s)];
            if (mc > g) g = mc;
        }
    for (unsigned g = 0; g < AMT_GROUPS; ++g) {
        gNow[g] = now[g];
        gLost[g] = lost[g];
        if (now[g] > gPeak[g]) gPeak[g] = now[g];
    }
    amethyst_thermal_limits[6] = invalid;
}
void thermalThread(void *, wait_result_t) {
    thread_set_thread_name(current_thread(), "amethyst-thermal");
    amt_throttle state[3] = {};
    uint32_t last = nowMs();
    for (;;) {
        sample();
        const uint32_t t = nowMs(), dt = t - last;
        last = t;
        int32_t hottest = AMT_NONE;
        if (gComfortOn && &native_battery_stats && native_battery_stats[0] == 4)
            gComfort = amt_comfort_level(gComfort, native_battery_stats[4]);
        for (unsigned g = 0; g < 3; ++g) {
            const int32_t mc = gNow[g];
            amt_throttle_update(&state[g], g == AMT_GPU ? &amt_trip_gpu : &amt_trip_cpu, mc, dt);
            const bool blind = state[g].blind || gLost[g];
            const uint32_t warm = g == AMT_GPU ? amt_comfort_gpu[gComfort] : amt_comfort_cpu[gComfort];
            amethyst_thermal_limits[1 + g] = (state[g].steps > warm ? state[g].steps : warm) | (blind ? AMT_BLIND : 0);
            gHits[g] = state[g].hits;
            if (blind) gBlindMs[g] = gBlindMs[g] + dt;
            if (mc > hottest) hottest = mc;
        }
        amethyst_thermal_limits[5] = amethyst_thermal_limits[5] + 1;
        __atomic_store_n(&amethyst_thermal_limits[4], t, __ATOMIC_RELEASE);
        // The stock passive poll is 10 ms; 20 ms near the trip points, 100 ms when cool.
        // With the screen off and nothing warm, twice a second (AmethystRest.h).
        if (hottest < 60000 && &amethyst_rest_sleep) amethyst_rest_sleep(100, AMETHYST_REST_THERMAL);
        else IOSleep(hottest >= 85000 ? 20 : 100);
    }
}
}  // namespace

extern "C" bool amethyst_chosen_u32(const char *name, uint32_t *value);
extern "C" void amethyst_thermal_probe(void) {
    if (amethyst_thermal_limits[0] != AMT_UNSET) return;
    unsigned mode = AMT_ON;
    // The command line is full, so /chosen amethyst-thermal can turn this off too; thermal= wins.
    if (!PE_parse_boot_argn("thermal", &mode, sizeof mode)) amethyst_chosen_u32("amethyst-thermal", &mode);
    if (mode > AMT_ON) mode = AMT_ON;
    uint32_t comfort = 1;
    amethyst_chosen_u32("amethyst-comfort", &comfort);
    gComfortOn = comfort != 0;
    for (unsigned g = 0; g < AMT_GROUPS; ++g) {gNow[g] = AMT_NONE; gPeak[g] = AMT_NONE;}
    amethyst_thermal_limits[4] = nowMs();
    amethyst_thermal_limits[0] = mode;
    if (!mode) return;
    for (unsigned c = 0; c < AMT_CONTROLLERS; ++c) {
        volatile const uint32_t *srot = mapReadOnly(AMT_SROT_BASE(c)), *tm = mapReadOnly(AMT_TM_BASE(c));
        if (!srot || !tm) {amethyst_thermal_limits[7] = 0x10 + c; continue;}
        gVersion[c] = srot[AMT_SROT_VERSION / 4];
        gCtrl[c] = srot[AMT_SROT_CTRL / 4];
        if (amt_controller_usable(gVersion[c], gCtrl[c])) gTm[c] = tm;
        else amethyst_thermal_limits[7] = 0x20 + c;
    }
    thread_t thread = nullptr;
    if (kernel_thread_start(thermalThread, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
    // Without the thread the samples grow old, and the governors take the fixed maximum.
}

// [thermal]: now/hottest since boot per group in degrees, then the limits. [thermal raw]: every sensor in tenths of a degree, x = no value.
extern "C" unsigned amethyst_thermal_row(unsigned index, char *row, unsigned size) {
    const uint32_t mode = amethyst_thermal_limits[0];
    if (index > 1 || !size || mode == AMT_UNSET || !mode) return 0;
    auto degrees = [](int32_t mc) {return mc == AMT_NONE ? -99 : mc / 1000;};
    const volatile uint32_t *l = amethyst_thermal_limits;
    if (index == 0)
        return (unsigned)snprintf(row, size, "[thermal] mode=%u n=%u warm=%u e=%d/%d p=%d/%d gpu=%d/%d ddr=%d/%d soc=%d/%d | limit e=%x p=%x gpu=%x hits=%u/%u/%u "
                                  "blind=%u/%u/%ums bad=%u map=%x age=%ums", mode, l[5], gComfort, degrees(gNow[AMT_E]), degrees(gPeak[AMT_E]), degrees(gNow[AMT_P]),
                                  degrees(gPeak[AMT_P]), degrees(gNow[AMT_GPU]), degrees(gPeak[AMT_GPU]), degrees(gNow[AMT_DDR]), degrees(gPeak[AMT_DDR]),
                                  degrees(gNow[AMT_OTHER]), degrees(gPeak[AMT_OTHER]), l[1], l[2], l[3], gHits[0], gHits[1], gHits[2], gBlindMs[0],
                                  gBlindMs[1], gBlindMs[2], l[6], l[7], nowMs() - l[4]);
    unsigned n = (unsigned)snprintf(row, size, "[thermal raw] v=%x/%x ctl=%x/%x", gVersion[0], gVersion[1], gCtrl[0], gCtrl[1]);
    for (unsigned c = 0; c < AMT_CONTROLLERS; ++c)
        for (unsigned s = 0; s < AMT_COUNT(c) && n < size; ++s)
            n += gMc[c][s] == AMT_NONE ? (unsigned)snprintf(row + n, size - n, "%sx", s ? " " : " | ")
                                       : (unsigned)snprintf(row + n, size - n, "%s%d", s ? " " : " | ", gMc[c][s] / 100);
    return n;
}
