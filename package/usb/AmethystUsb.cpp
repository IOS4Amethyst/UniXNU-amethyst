// SPDX-License-Identifier: BSD-2-Clause-Patent
// The phone's USB port as a serial device that shows the kernel log to a computer (UsbGadget.c), device mode only. Off by default.
// Switch: u32 "amethyst-usb" in /chosen, or the boot argument usb=N, which wins. Bits 3:0 the stage, each including the ones before it:
//   1 read and log the port's hardware, no writes            2 power domain, reset, clocks, controller identity
//   3 repeater, PHY and the SMMU stream, not connected       4 connect: a serial port appears on the computer
//   5 instead of the serial port, Apple's own USB device stack (AmethystUsbApple.cpp): the computer sees an iPhone
// Bit 4 (0x10): any port type counts as a computer's. Bit 5 (0x20): take the SMMU stream over from the boot loader's mapping.
// Stages 2 to 5 wait until the battery manager reports a computer's port (SDP or CDP) for 3 s, so charger detection keeps D+ and D-;
// unplugging releases them at once. Nothing here changes a rail, a charge setting or VBUS, and only stage 5 uses an interrupt.
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <IOKit/IORegistryEntry.h>
#include <libkern/c++/OSData.h>
#include <kern/task.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>
#include "BootResetCore.h"
#include "../SmmuTableLock.h"
#include "AmethystUsbApple.h"
#include "UsbGadget.h"
#include "UsbHw.h"
#include "UsbRole.h"

extern "C" volatile int32_t native_charger_stats[16] __attribute__((weak_import));   // wifi/ShengBattery.cpp: [0] online [1] type [2] adapter
struct boot_log_msgbuf {int msg_magic, msg_size, msg_bufx, msg_bufr; char *msg_bufc;};
extern "C" struct boot_log_msgbuf *msgbufp;
extern "C" {
char amethyst_usb_rows[4][256];                    // BootLog.c prints those that are set
void amethyst_usb_probe(void);
void amethyst_usb_log_slot(const char *text);      // BootLog.c: the newest log slot's text
}

namespace {
constexpr uint32_t kStartDelayMs = 40000;          // after the GPU, touch and Wi-Fi have set up their SMMU streams
constexpr unsigned kAttempts = 3;                  // for each plug-in
constexpr uint32_t kRingBytes = 1u << 17;
uint32_t gConfig;
IOMemoryMap *gMaps[UsbBlocks], *gSmmuMap, *gDmaMap;
volatile uint32_t *gRegs[UsbBlocks], *gSmmu, *gObs, *gChn;
br_arbiter gArb;
int gApid = -1, gOwner = -1;
usb_gadget gGadget;
usb_ring gRing;
uint32_t gMsgAt;
bool gMsgStarted;

volatile uint32_t *mapRegs(uint64_t pa, uint64_t bytes, IOMemoryMap **keep) {
    IODeviceMemory *memory = IODeviceMemory::withRange(pa, bytes);
    IOMemoryMap *map = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    if (memory) memory->release();
    if (keep) *keep = map;
    return map ? reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress()) : nullptr;
}
inline void barrier() {__asm__ volatile("dsb sy" ::: "memory");}
uint32_t regRd(void *, usb_block block, uint32_t offset) {const uint32_t v = gRegs[block][offset / 4]; barrier(); return v;}
void regWr(void *, usb_block block, uint32_t offset, uint32_t value) {barrier(); gRegs[block][offset / 4] = value; barrier();}
uint32_t smmuRd(void *, unsigned offset) {return gSmmu[offset / 4];}
void smmuWr(void *, unsigned offset, uint32_t value) {barrier(); gSmmu[offset / 4] = value; barrier();}
void delayUs(void *, uint32_t us) {if (us >= 1000) IOSleep((us + 999) / 1000); else IODelay(us);}
// A bus command can fail once (gpu42-16kaud124, the fourth plug-in): each is tried again a few times. Repeating one does no harm, they set
// or read whole registers.
uint32_t gRptBad;                                  // failed commands so far, << 16 | the last one's register << 8 | its result
template <typename F> int rptTry(uint8_t reg, F command) {
    int rc = -1;
    for (unsigned n = 0; n < 5; ++n) {
        if ((rc = command()) == 0) return 0;
        gRptBad = ((gRptBad >> 16) + 1) << 16 | (uint32_t)reg << 8 | (uint32_t)(rc & 0xff);
        IOSleep(2);
    }
    return rc;
}
int rptRd(void *, uint8_t reg, uint8_t *value) {
    return gApid < 0 ? -1 : rptTry(reg, [=] {return br_read8(gObs, &gArb, gApid, reg, value);});
}
// Only this processor's own arbiter channel: another owner's would be refused or, worse, disturb it.
int rptWr(void *, uint8_t reg, uint8_t value) {
    return gApid < 0 || gOwner != gArb.ee ? -1 : rptTry(reg, [=] {return br_write8(gChn, gApid, reg, value);});
}
const usb_io kIo = {nullptr, regRd, regWr, rptRd, rptWr, delayUs};
const smmu_io kSmmuIo = {nullptr, smmuRd, smmuWr};

bool mapAll() {
    gRegs[UsbGcc] = mapRegs(USB_GCC_PA, 0x40000, &gMaps[UsbGcc]);
    gRegs[UsbCtl] = mapRegs(USB_CTL_PA, 0x100000, &gMaps[UsbCtl]);
    gRegs[UsbPhy] = mapRegs(USB_PHY_PA, 0x1000, &gMaps[UsbPhy]);
    gRegs[UsbEud] = mapRegs(USB_EUD_PA, 0x1000, &gMaps[UsbEud]);
    gSmmu = mapRegs(USB_SMMU_PA, 0xd0000, &gSmmuMap);
    // The SPMI arbiter's windows (AsteroidsWifi.cpp uses the same ones), and the channel of the repeater's peripheral.
    gArb = {mapRegs(0xc400000, 0x3000, nullptr), mapRegs(0xc42d000, 0x4000, nullptr), 0};
    if (gArb.core && gArb.cnfg) {
        const uint32_t apids = gArb.core[BR_FEATURES / 4] & BR_FEATURES_APIDS_MASK;
        if (gArb.core[0] >= BR_VERSION_V7_MIN && gArb.core[0] < BR_VERSION_V8_MIN && apids && apids <= 1024) {
            gObs = mapRegs(0xc440000, ((uint64_t)BR_OBS_APID_STRIDE * apids + 0xfff) & ~0xfffull, nullptr);
            gChn = mapRegs(0xc500000, (uint64_t)BR_CHNL_APID_STRIDE * apids, nullptr);
            for (uint32_t i = 0; gObs && gChn && i < apids; ++i) {
                const uint32_t map = gArb.core[(BR_APID_MAP + 4 * i) / 4];
                if (!map || ((map >> 8) & 0xfff) != USB_RPT_PPID) continue;
                const int owner = (int)(gArb.cnfg[(BR_CNFG_OWNER + 4 * i) / 4] & 7u);
                if (gApid < 0 || owner == gArb.ee) {gApid = (int)i; gOwner = owner;}
            }
        }
    }
    return gRegs[UsbGcc] && gRegs[UsbCtl] && gRegs[UsbPhy] && gRegs[UsbEud] && gSmmu;
}
// Contiguous kernel memory seen through a second, write-combined mapping (Normal non-cacheable on this kernel, see AsteroidsWifi.cpp).
bool allocateDma(uint64_t *pa) {
    IOBufferMemoryDescriptor *memory = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
        kernel_task, static_cast<IOOptionBits>(kIODirectionInOut) | static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous), UgBytes, 0xfffffc000ull);
    if (!memory) return false;
    if (memory->prepare() != kIOReturnSuccess) {memory->release(); return false;}
    addr64_t length = 0;
    *pa = memory->getPhysicalSegment(0, &length, kIOMemoryMapperNone);
    IODeviceMemory *device = nullptr;
    if (*pa && !(*pa & 0xfff) && length >= UgBytes) {
        // the zeros the allocator wrote leave the cache before the other mapping is used
        uint64_t ctr; __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
        const uintptr_t line = 4ull << ((ctr >> 16) & 15), start = reinterpret_cast<uintptr_t>(memory->getBytesNoCopy());
        for (uintptr_t at = start; at < start + UgBytes; at += line) __asm__ volatile("dc civac, %0" :: "r"(at) : "memory");
        barrier();
        device = IODeviceMemory::withRange(*pa, UgBytes);
    }
    gDmaMap = device ? device->map(kIOMapAnywhere | kIOMapWriteCombineCache) : nullptr;
    if (device) device->release();
    if (!gDmaMap) {memory->complete(); memory->release(); return false;}
    return true;   // the memory stays allocated until reboot
}
// What the computer reads: the log rows first, then the kernel's message buffer from its oldest byte on.
uint32_t source(void *, uint8_t *out, uint32_t max) {
    uint32_t n = usb_ring_get(&gRing, out, max);
    const boot_log_msgbuf *m = msgbufp;
    if (n || !m || !m->msg_bufc || m->msg_size <= 0) return n;
    const uint32_t size = (uint32_t)m->msg_size, end = (uint32_t)m->msg_bufx < size ? (uint32_t)m->msg_bufx : 0;
    if (!gMsgStarted || gMsgAt >= size) {gMsgAt = (end + 1) % size; gMsgStarted = true;}
    while (gMsgAt != end && n < max) {
        const char c = m->msg_bufc[gMsgAt];
        gMsgAt = (gMsgAt + 1) % size;
        if (c) out[n++] = (uint8_t)c;
    }
    return n;
}

struct Status {int state, error; uint32_t id, slot, old; unsigned attempts; const char *smmu; usb_role_state role;};
Status gStatus = {0, 0, 0, 0xffffffffu, 0xffffffffu, 0, "", {RoleNone, RoleNone, 0, 0}};
void row(unsigned index, const char *format, ...) __attribute__((format(printf, 2, 3)));
void row(unsigned index, const char *format, ...) {
    char text[sizeof amethyst_usb_rows[0]];
    va_list args;
    va_start(args, format);
    vsnprintf(text, sizeof text, format, args);
    va_end(args);
    memcpy(amethyst_usb_rows[index], text, sizeof text);
}
void statusRow() {
    const usb_gadget &g = gGadget;
    const bool online = &native_charger_stats != nullptr;
    row(0, "[usb] cfg=%x st=%d err=%d id=%x role=%d/%u port=%d/%d/%d try=%u smmu=%u/%x %.20s spd=%u rst=%u con=%u set=%u stl=%u cfgd=%u dtr=%u tx=%llu "
        "ev=%u bad=%u cmd=%u/%u/%x", gConfig, gStatus.state, gStatus.error, gStatus.id, gStatus.role.role, gStatus.role.changes,
        online ? native_charger_stats[0] : -9, online ? native_charger_stats[1] : -9, online ? native_charger_stats[2] : -9, gStatus.attempts,
        gStatus.slot, gStatus.old, gStatus.smmu, g.speed, g.resets, g.connects, g.setups, g.stalls, g.configured, g.dtr, g.sent, g.events,
        g.bad_events, g.cmd_errors, g.cmd_timeouts, g.last_bad_cmd);
    if ((gConfig & 15) == 5) {
        char text[200];
        amethyst_usb_apple_text(text, sizeof text, gStatus.state >= 2);
        row(3, "[usb-apple]%s bus=%x", text, gRptBad);
    }
}
void survey() {
    usb_survey s;
    usb_hw_survey(&kIo, &kSmmuIo, &s);
    row(1, "[usb-clk] gdsc=%x bcr=%x phybcr=%x clk=%x/%x/%x/%x/%x rcg=%x/%x smr=%u@%u %x s2cr=%x rpt=%d ch=%d/%d %02x %02x %02x %02x", s.gdsc, s.bcr,
        s.phy_bcr, s.master, s.sleep, s.mock, s.noc, s.aggre, s.master_cfg, s.mock_cfg, s.smmu_matches, s.smmu_slot, s.smr, s.s2cr, s.rpt_rc,
        gApid, gOwner, s.rpt[0], s.rpt[1], s.rpt[2], s.rpt[3]);
    row(2, "[usb-core] pwr=%u id=%x gctl=%x dcfg=%x dctl=%x dsts=%x phycfg=%x fifo1=%x qs=%x hs=%x eud=%x phy=%x/%x", s.powered, s.id, s.gctl,
        s.dcfg, s.dctl, s.dsts, s.phycfg, s.txfifo1, s.general, s.hsphy, s.eud, s.phy_common0, s.phy_cfg2);
    IOLog("%s\n%s\n", amethyst_usb_rows[1], amethyst_usb_rows[2]);
}
int attach(unsigned stage, uint64_t pa) {
    int rc = usb_hw_core_on(&kIo, &gStatus.id);
    if (rc) return rc;
    gStatus.state = 2;
    if (stage < 3) return 0;
    SmmuTableLock lock;
    gStatus.smmu = usb_smmu_attach(&kSmmuIo, pa, UgBytes, (gConfig >> 5) & 1, &gStatus.slot, &gStatus.old);
    lock.release();
    if (gStatus.smmu) return -40;
    gStatus.smmu = "ok";
    if ((rc = usb_hw_phy_on(&kIo)) != 0) return rc;
    gStatus.state = 3;
    if (stage < 4) return 0;
    usb_hw_session(&kIo, 1);
    gMsgStarted = false;
    rc = ug_start(&gGadget, &kIo, reinterpret_cast<volatile uint8_t *>(gDmaMap->getVirtualAddress()), pa, source, nullptr);
    if (rc) return -50 + rc;
    gStatus.state = 4;
    return 0;
}
// Stage 5: the controller is reset once; Apple's driver keeps it from then on and only the PHY goes away with the cable.
int attachApple() {
    static bool ready;
    int rc = ready ? 0 : usb_hw_core_on(&kIo, &gStatus.id);
    if (rc) return rc;
    gStatus.state = 2;
    if ((gStatus.smmu = amethyst_usb_apple_map()) != nullptr) return -40;
    gStatus.smmu = "apple";
    if ((rc = usb_hw_phy_on(&kIo)) != 0) return rc;
    gStatus.state = 3;
    if ((rc = amethyst_usb_apple_start(&kIo)) != 0) return rc;
    ready = true;
    gStatus.state = 5;
    return amethyst_usb_apple_cable(true);
}
// True when the hardware is quiet; false: the controller may still use the memory, so it is left alone until reboot.
bool detach(unsigned stage) {
    bool quiet = true;
    if (stage == 5) quiet = amethyst_usb_apple_cable(false) == 0;
    else if (stage >= 4 && gGadget.io) {
        quiet = ug_stop(&gGadget) == 0;
        usb_hw_session(&kIo, 0);
    }
    if (stage >= 3 && gStatus.error != UsbErrEud) usb_hw_phy_off(&kIo);
    return quiet;
}
void worker(void *, wait_result_t) {
    thread_set_thread_name(current_thread(), "amethyst_usb");
    const unsigned stage = gConfig & 15;
    row(0, "[usb] cfg=%x st=0 waiting", gConfig);
    IOSleep(kStartDelayMs);
    if (!mapAll()) {gStatus.error = -10; statusRow(); return;}
    survey();
    gStatus.state = 1;
    statusRow();
    if (stage < 2) return;
    uint64_t pa = 0;
    if (stage >= 3 && stage < 5 && !allocateDma(&pa)) {gStatus.error = -12; statusRow(); return;}
    if (stage == 4) {
        gRing.data = static_cast<uint8_t *>(IOMallocData(kRingBytes));
        __atomic_store_n(&gRing.size, gRing.data ? kRingBytes : 0, __ATOMIC_RELEASE);
    }
    bool attached = false, surveyed = false;
    uint32_t sinceRole = 0, sinceRow = 0;
    for (;;) {
        const uint32_t step = attached && gStatus.state == 4 ? 2 : 100;
        IOSleep(step);
        if (attached && gStatus.state == 4) ug_poll(&gGadget);
        if ((sinceRow += step) >= 2000) {
            sinceRow = 0;
            if (stage == 5) amethyst_usb_apple_poll();
            statusRow();
        }
        if ((sinceRole += step) < 100) continue;
        const uint32_t elapsed = sinceRole;
        sinceRole = 0;
        const bool known = &native_charger_stats != nullptr;
        const usb_role wanted = known ? usb_role_wanted(native_charger_stats[0], native_charger_stats[1], native_charger_stats[2], (gConfig >> 4) & 1) : RoleNone;
        if (!usb_role_step(&gStatus.role, wanted, elapsed)) continue;
        if (gStatus.role.role == RoleDevice) {
            for (unsigned n = 0; n < kAttempts && !attached; ++n) {
                if (n) IOSleep(500);
                ++gStatus.attempts;
                gStatus.error = stage == 5 ? attachApple() : attach(stage, pa);
                attached = gStatus.error == 0;
                if (!surveyed) {surveyed = true; survey();}
                if (!attached && !detach(gStatus.state >= 2 ? stage : 0)) {gStatus.error -= 1000; statusRow(); return;}
            }
        } else if (attached) {
            attached = false;
            if (!detach(stage)) {gStatus.error = -1000; statusRow(); return;}
            gStatus.state = 1;
        }
        statusRow();
        IOLog("%s\n", amethyst_usb_rows[0]);
    }
}
}

extern "C" void amethyst_usb_log_slot(const char *text) {
    if (__atomic_load_n(&gRing.size, __ATOMIC_ACQUIRE) && gGadget.configured && gGadget.dtr) usb_ring_put(&gRing, text, (uint32_t)strnlen(text, 0x10000));
}
extern "C" void amethyst_usb_probe(void) {
    static bool started;
    if (started) return;
    started = true;
    if (!PE_parse_boot_argn("usb", &gConfig, sizeof gConfig)) {
        IORegistryEntry *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane);
        OSData *value = chosen ? OSDynamicCast(OSData, chosen->getProperty("amethyst-usb")) : nullptr;
        if (value && value->getLength() == sizeof gConfig) memcpy(&gConfig, value->getBytesNoCopy(), sizeof gConfig);
        OSSafeReleaseNULL(chosen);
    }
    if (!(gConfig & 15) || (gConfig & 15) > 5) {gConfig = 0; return;}
    thread_t thread;
    if (kernel_thread_start(worker, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
}
