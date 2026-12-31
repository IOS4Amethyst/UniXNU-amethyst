// SPDX-License-Identifier: BSD-2-Clause-Patent
// The camera LED. /chosen amethyst-torch=N blinks the four LED outputs in turn, 45 s after the start and once more, at N mA (5 to 100): a test.
// iOS has no way to it yet, its flashlight button needs a camera service. Nothing runs without the switch.
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <kern/thread.h>
#include "BootResetCore.h"
#include "TorchCore.h"
extern "C" {
bool amethyst_chosen_u32(const char *name, uint32_t *value);
void amethyst_sensor_log(const char *line) __attribute__((weak_import));
void amethyst_torch_start(void);
}
namespace {
constexpr uint64_t kCore = 0xc400000, kObserver = 0xc440000, kChannels = 0xc500000, kConfig = 0xc42d000;
constexpr uint64_t kPage = 0x4000;
struct Port {br_arbiter arbiter; volatile uint32_t *read, *write; int apid;} gPort;
uint32_t gMa;

volatile uint32_t *mapRegs(uint64_t base, uint64_t bytes) {
    const uint64_t start = base & ~(kPage - 1), end = (base + bytes + kPage - 1) & ~(kPage - 1);
    IODeviceMemory *memory = IODeviceMemory::withRange(start, end - start);
    IOMemoryMap *map = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;     // lives until reboot
    OSSafeReleaseNULL(memory);
    return map ? reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress() + (base - start)) : nullptr;
}
// The bus refuses a command now and then (wifi/AsteroidsWifi.cpp).
int readReg(void *, uint8_t reg, uint8_t *value) {
    int e = 1;
    for (unsigned i = 0; i < 20 && (e = br_read8(gPort.read, &gPort.arbiter, gPort.apid, reg, value)); ++i) IOSleep(1);
    return e;
}
int writeReg(void *, uint8_t reg, uint8_t value) {
    int e = 1;
    for (unsigned i = 0; i < 20 && (e = br_write8(gPort.write, gPort.apid, reg, value)); ++i) IOSleep(1);
    return e;
}
int openPort() {
    gPort.arbiter = {mapRegs(kCore, 0x3000), mapRegs(kConfig, 0x4000), 0};
    if (!gPort.arbiter.core || !gPort.arbiter.cnfg) return -12;
    const uint32_t version = gPort.arbiter.core[0], count = gPort.arbiter.core[BR_FEATURES / 4] & BR_FEATURES_APIDS_MASK;
    if (version < BR_VERSION_V7_MIN || version >= BR_VERSION_V8_MIN || !count || count > 1024) return -95;
    gPort.apid = -1;
    for (uint32_t i = 0; i < count && gPort.apid < 0; ++i) {
        const uint32_t entry = gPort.arbiter.core[(BR_APID_MAP + 4 * i) / 4];
        if (entry && ((entry >> 8) & 0xfff) == TORCH_PPID && !(gPort.arbiter.cnfg[(BR_CNFG_OWNER + 4 * i) / 4] & 7u)) gPort.apid = static_cast<int>(i);
    }
    if (gPort.apid < 0) return -2;                      // not ours to write
    gPort.read = mapRegs(kObserver, static_cast<uint64_t>(BR_OBS_APID_STRIDE) * count);
    gPort.write = mapRegs(kChannels, static_cast<uint64_t>(BR_CHNL_APID_STRIDE) * count);
    return gPort.read && gPort.write ? 0 : -12;
}
void testThread(void *, wait_result_t) {
    const TorchBus bus = {nullptr, readReg, writeReg};
    char line[100];
    unsigned used = 0;
    const int port = openPort();
    for (unsigned round = 0; round < 2 && !port; ++round) {
        IOSleep(round ? 20000 : 45000);
        // LED n blinks n + 1 times: whoever watches can tell which one it is. Per LED: errors on/off, channels, the two fault registers.
        used = (unsigned)snprintf(line, sizeof line, "[torch] ma=%u apid=%d", gMa, gPort.apid);
        for (uint8_t led = 0; led < TORCH_LEDS; ++led) {
            uint8_t first = 0, second = 0, during = 0;
            int off = 0, e = 0;
            for (unsigned blink = 0; blink <= led && !e && !off; ++blink) {
                if ((e = torch_on(&bus, led, gMa, 1))) break;
                IOSleep(350);
                readReg(nullptr, TORCH_STATUS1, &first);
                readReg(nullptr, TORCH_STATUS2, &second);
                readReg(nullptr, TORCH_CHANNELS, &during);
                IOSleep(350);
                off = torch_off(&bus, led);
                IOSleep(400);
            }
            if (used < sizeof line) used += (unsigned)snprintf(line + used, sizeof line - used, " | %d/%d %x %x/%x", e, off, during, first, second);
            IOSleep(2000);
        }
    }
    if (port) snprintf(line, sizeof line, "[torch] ma=%u port=%d", gMa, port);
    // The log is a ring: say it again now and then, or the sensors' own rows push it out.
    for (unsigned i = 0; i < 60; ++i) {
        if (amethyst_sensor_log) amethyst_sensor_log(line);
        IOSleep(60000);
    }
    thread_terminate(current_thread());
}
} // namespace

extern "C" void amethyst_torch_start(void) {
    static volatile uint32_t once;
    if (__atomic_exchange_n(&once, 1u, __ATOMIC_ACQ_REL) || !amethyst_chosen_u32("amethyst-torch", &gMa) || !gMa) return;
    if (gMa > TORCH_MAX_MA) gMa = TORCH_MAX_MA;
    thread_t thread;
    if (kernel_thread_start(testThread, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
}
