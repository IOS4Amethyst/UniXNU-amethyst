// SPDX-License-Identifier: BSD-2-Clause-Patent
// The time at boot. Nothing here told XNU the time, so every boot started in 1970 until the network set it, about 100 s later. iOS stores dates
// from that window: dasd kept "budgets last modulated" in 1970 and then spent a quarter of an hour at 70 % CPU on 56 years of slots.
//
// The PMK8550's clock counts seconds and cannot be set from here; its difference to UTC is not known to the firmware (Android keeps it in its own
// data). So there are two boot arguments, both unix seconds:
//   clock-base=N     never start earlier than this; the pack script writes the time the image was made
//   clock-offset=N   UTC minus the PMIC clock, from the [clock] row of an earlier boot
// Without clock-offset, or when the sum is before the base or more than five years after it, time starts at the base. Without both nothing changes.
// The clock chip is only read. Register facts: Linux drivers/rtc/rtc-pm8xxx.c (pmk8350_regs), refs/dt/qcom/pmk8550.dtsi rtc@6100.
#include <IOKit/IOLib.h>
#include <IOKit/IODeviceMemory.h>
#include <pexpert/pexpert.h>
#include <kern/clock.h>
#include <stdint.h>
#include "touch/AmethystSpmiRead.h"

// [0] source at boot: 0 none, 1 base, 2 PMIC clock; [1] seconds given to XNU at boot; [2] PMIC seconds then; [3] last read error, 0 good;
// [4] UTC minus PMIC clock when iOS last set the time, 0 never; [5] times iOS set it; [6] uptime then, s.
// [7] arbiter channels found for the clock (low half) and SID 0 peripherals 0x60..0x6f that have one (high half, a bit each).
extern "C" {volatile uint32_t amethyst_clock_stats[8];}

namespace {
constexpr uint32_t kFiveYears = 5u * 366 * 86400;
constexpr unsigned kRtcPpid = 0x061, kRtcRead = 0x48;
uintptr_t gObserver;
int gChannel = -1;
bool gMapped;

uint32_t rd(void *p, unsigned o) {
    uint32_t v; const uintptr_t a = reinterpret_cast<uintptr_t>(p) + o;
    __asm__ volatile("ldr %w0, [%1]" : "=r"(v) : "r"(a) : "memory"); return v;
}
void wr(void *p, unsigned o, uint32_t v) {
    const uintptr_t a = reinterpret_cast<uintptr_t>(p) + o;
    __asm__ volatile("str %w0, [%1]\n\tdsb sy" :: "r"(v), "r"(a) : "memory");
}
void delay(void *) {IODelay(1);}
IOMemoryMap *map(uint64_t pa, unsigned size, IOOptionBits flags) {
    IODeviceMemory *m = IODeviceMemory::withRange(pa, size);
    IOMemoryMap *v = m ? m->map(flags) : nullptr;
    if (m) m->release();
    if (v && !v->getVirtualAddress()) {v->release(); v = nullptr;}
    return v;
}
// As AmethystButtons.cpp: the arbiter's channel for the clock's peripheral, then reads through the observer. Its channel is its own.
bool open() {
    if (gMapped) return gChannel >= 0;
    gMapped = true;
    IOMemoryMap *core = map(0xc400000, 0x3000, kIOMapReadOnly | kIOMapInhibitCache), *obs = map(0xc440000, 0x8000, kIOMapInhibitCache);
    if (core && obs) {
        void *base = reinterpret_cast<void *>(core->getVirtualAddress());
        const uint32_t version = rd(base, 0), count = rd(base, 4) & 2047;
        if (version >= 0x70000000 && version < 0x80000000 && count && count <= 1024) {
            unsigned found = 0, near = 0;
            for (unsigned i = 0; i < count; ++i) {
                const uint32_t m = rd(base, 0x2000 + 4 * i);
                const unsigned ppid = (m >> 8) & 4095;
                if (!m || (ppid & ~15u) != (kRtcPpid & ~15u)) continue;
                near |= 1u << (ppid & 15);
                // Two owners have two channels; a read through the observer is good on either (Linux read_apid_map_v5 keeps one too).
                if (ppid == kRtcPpid && !found++) gChannel = (int)i;
            }
            amethyst_clock_stats[7] = near << 16 | found;
        }
        gObserver = obs->getVirtualAddress();
    }
    if (core) core->release();
    if (gChannel < 0) {if (obs) obs->release(); amethyst_clock_stats[3] = 19; return false;}
    return true;   // the observer's mapping stays
}
bool bytes(uint8_t *out, unsigned n) {
    for (unsigned i = 0; i < n; ++i) {
        uint32_t status = 0;
        const int rc = amethyst_spmi_read8(reinterpret_cast<void *>(gObserver), rd, wr, delay, (unsigned)gChannel, kRtcRead + i, out + i, &status);
        if (rc) {amethyst_clock_stats[3] = (uint32_t)-rc; return false;}
    }
    return true;
}
bool rtc(uint32_t *seconds) {
    if (!open()) return false;
    uint8_t v[4], again;
    if (!bytes(v, 4) || !bytes(&again, 1)) return false;
    if (again < v[0] && !bytes(v, 4)) return false;   // the low byte wrapped between the reads
    *seconds = v[0] | (uint32_t)v[1] << 8 | (uint32_t)v[2] << 16 | (uint32_t)v[3] << 24;
    amethyst_clock_stats[3] = 0;
    return true;
}
uint32_t uptime() {uint64_t ns; absolutetime_to_nanoseconds(mach_absolute_time(), &ns); return (uint32_t)(ns / 1000000000ull);}
}  // namespace

// IOPlatformExpert.cpp asks when the platform has no time of its own. 0: no answer.
extern "C" uint64_t native_clock_now(void) {
    uint32_t base = 0, offset = 0, seconds = 0;
    if (!PE_parse_boot_argn("clock-base", &base, sizeof base) || base < 1700000000u) return 0;
    if (!PE_parse_boot_argn("clock-offset", &offset, sizeof offset)) offset = 0;
    uint64_t now = (uint64_t)base + uptime();
    uint32_t source = 1;
    const bool read = rtc(&seconds);
    if (read && offset) {
        const uint64_t real = (uint64_t)offset + seconds;
        if (real >= base && real - base < kFiveYears) {now = real; source = 2;}
    }
    if (!amethyst_clock_stats[0]) {
        amethyst_clock_stats[1] = (uint32_t)now;
        amethyst_clock_stats[2] = read ? seconds : 0;
        amethyst_clock_stats[0] = source;
    }
    return now;
}
// iOS set the time (the network's): the difference goes to the log, for the next image.
extern "C" void native_clock_set(uint64_t utc) {
    uint32_t base = 0, seconds = 0;
    if (!PE_parse_boot_argn("clock-base", &base, sizeof base) || base < 1700000000u) return;
    if (utc < base || utc > UINT32_MAX || !rtc(&seconds) || seconds >= utc) return;
    amethyst_clock_stats[4] = (uint32_t)utc - seconds;
    amethyst_clock_stats[6] = uptime();
    amethyst_clock_stats[5] = amethyst_clock_stats[5] + 1;
}
