// SPDX-License-Identifier: BSD-2-Clause-Patent
// The kernel side of direct scanout and vsync on amethyst (logic: AmethystDpuCore.h; caller: patches/gop-framebuffer/scanout-amethyst.patch).
//
// Off unless /chosen has a u32 "amethyst-scan" (added to the ADT, no boot argument needed) or the boot argument dpu=<n> is given:
//   1  read the display registers once and log them, nothing is written
//   2  vsync from the display interrupt instead of the work loop timer
//   4  the GPU copy goes to a frame buffer of our own with the GPU's 5120 byte rows; the plane is pointed at it
//   8  the plane is pointed at the compositor's surfaces, no copy
// /chosen "amethyst-scan-packed" = 1 (with 8): the compositor draws compressed pictures, which the GPU fills and the display reads with less memory
// traffic. The GPU driver asks which surfaces are on screen (amethyst_scan_link) and links a compressed companion to each; the plane then shows the
// companion. The surface itself is not drawn any more, so nothing else may be shown for it.
// Every step first requires the boot loader's set-up to be the expected one. Any failure puts the plane back on the boot loader's frame
// buffer and leaves the copy path in charge until the next boot. Log row: [scan] (BootLog.c).
#pragma once
#include <IOKit/IOLib.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IORegistryEntry.h>
#include <libkern/c++/OSData.h>
#include <pexpert/pexpert.h>
#include "AmethystDpuCore.h"

extern "C" {
// [0] switch, [1] parts running (same bits), [2] first refusal of scanout (amethyst_scan::Why), [3] of vsync, [4] version, [5] pipe + 1,
// [6] CTL + 1, [7] source address, [8] size, [9] stride, [10] format, [11] CTL fetch pipes, [12] SMMU group << 16 | bank, [13] CBAR,
// [14] SCTLR before, [15..18] first fault FSR, FAR low, FAR high, FSYNR0, [19] flips, [20] back to the boot frame buffer, [21] underruns
// at the start, [22] vsync attach result, [23] frames that gave up on the GPU fence, [24] longest latch (us), [25] slots mapped.
volatile uint32_t native_board_scan[26];
volatile uint32_t native_board_packed[16];      // see native_board_scan_packed_stats
bool amethyst_chosen_u32(const char *name, uint32_t *value) __attribute__((weak_import));
volatile uint32_t native_board_scan_raw[16];   // the four pipes' address, size, stride, format
int armcpu_spi_attach(uint32_t, bool, void (*)(void *), void *, uint32_t *, uint64_t *) __attribute__((weak_import));
}

namespace amethyst_scan {
constexpr uint64_t kMdssBase = 0xae00000, kMdssBytes = 0x84000, kSmmuBase = 0x15000000;
constexpr uint32_t kIntid = 32 + 83;   // volcano-sde-common.dtsi: mdss interrupts <0 83 4>, level high
// Our own frame buffer: inside the display's reserved memory (volcano-sde-display.dtsi splash region, MemoryMapLib.c Display_Reserved
// 0xe3940000 + 0x2b00000), above the boot frame buffer (ends 0xe45df100) and below the audio buffer (0xe6200000).
constexpr uint64_t kWide = 0xe4940000;
constexpr uint32_t kWideStride = 5120;
enum : uint32_t {ModeProbe = 1, ModeVsync = 2, ModeWide = 4, ModeFlip = 8, ModeAll = 15};

struct KernelIo {
    volatile uint32_t *mdss = nullptr, *smmu = nullptr;
    uint32_t rd(uint32_t at) {return mdss[at / 4];}
    void wr(uint32_t at, uint32_t value) {mdss[at / 4] = value;}
    uint32_t srd(uint32_t at) {return smmu[at / 4];}
    void swr(uint32_t at, uint32_t value) {smmu[at / 4] = value;}
    void barrier() {__asm__ volatile("dsb sy; isb" ::: "memory");}
    void delay(uint32_t us) {if (us >= 500 && ml_get_interrupts_enabled()) IOSleep(1); else IODelay(us);}
    void clean(const void *start, size_t bytes) {
        for (size_t at = 0; at < bytes; at += 64) __asm__ volatile("dc civac, %0" :: "r"(static_cast<const uint8_t *>(start) + at) : "memory");
        barrier();
    }
};
// constinit: this file must not add a static constructor, nothing promises to run it before start().
static constinit KernelIo gIo;
static constinit Core<KernelIo> gCore(gIo);
static bool gKnown, gStarted;   // the plane's set-up was recognised; start() ran
static volatile uint32_t gOn;
static uint64_t gWideBytes;
static IOSimpleLock *gFlipLock;   // a flip against the screen going off or on (native_board_scan_pause)
// Compressed companions, by the first page of the surface they stand for. The driver frees a companion through the GPU client, which calls
// amethyst_scan_unlink first; the display holds its own reference and wiring to what it shows.
struct Link {uint64_t anchor; IOMemoryDescriptor *memory; Packed layout;};
constexpr unsigned kLinks = 16;
static Link gLinks[kLinks];
static volatile uint64_t gSlotAnchor[kSlots];
static IOLock *gLinkLock;
static uint32_t gHeight, gWidth;
static void (*volatile gVsyncTo)(void *);
static void *volatile gVsyncContext;

static IOMemoryMap *mapRange(uint64_t base, uint64_t bytes) {
    IODeviceMemory *memory = IODeviceMemory::withRange(base, bytes);
    IOMemoryMap *map = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    if (memory) memory->release();
    if (map && !map->getVirtualAddress()) {map->release(); map = nullptr;}
    return map;
}
static uint32_t readSwitch() {
    uint32_t mode = 0;
    if (IORegistryEntry *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane)) {
        OSData *data = OSDynamicCast(OSData, chosen->getProperty("amethyst-scan"));
        if (data && data->getLength() == sizeof mode) memcpy(&mode, data->getBytesNoCopy(), sizeof mode);
        chosen->release();
    }
    unsigned argument = 0;
    if (PE_parse_boot_argn("dpu", &argument, sizeof argument)) mode = argument;
    return mode > ModeAll ? 0 : mode;
}
static void report() {
    volatile uint32_t *s = native_board_scan;
    s[1] = gOn; s[4] = gCore.version; s[5] = uint32_t(gCore.pipe + 1); s[6] = uint32_t(gCore.ctl + 1); s[7] = gCore.addr; s[8] = gCore.size;
    s[9] = gCore.stride; s[10] = gCore.format; s[11] = gCore.fetch; s[12] = gCore.group << 16 | (gCore.bank & 0xffff); s[13] = gCore.cbar;
    s[14] = gCore.sctlr; s[15] = gCore.fsr; s[16] = gCore.farLo; s[17] = gCore.farHi; s[18] = gCore.fsynr;
}
static void refuse(Why why) {if (!native_board_scan[2]) native_board_scan[2] = why; report();}

static Why startTranslation() {
    IOMemoryMap *map = mapRange(kSmmuBase, kSmmuBytes);
    if (!map) return NoMemory;
    gIo.smmu = reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress());
    // Whole CPU pages, one physical run: every table is addressed as start + n * 4096. Kept until the reboot once the SMMU uses it.
    IOBufferMemoryDescriptor *tables = IOBufferMemoryDescriptor::inTaskWithOptions(
        kernel_task, IOOptionBits(kIODirectionInOut) | IOOptionBits(kIOMemoryPhysicallyContiguous) | IOOptionBits(kIOMemoryMapperNone),
        round_page(kTableBytes), PAGE_SIZE);
    IOByteCount run = 0;
    const uint64_t pa = tables ? tables->getPhysicalSegment(0, &run, kIOMemoryMapperNone) : 0;
    const Why why = gCore.translate(tables ? static_cast<uint64_t *>(tables->getBytesNoCopy()) : nullptr, pa, run);
    if (why != Fine) {
        // After a failed undo a walker might still hold the table's address: only memory the SMMU never saw goes back.
        if (tables && why < SmmuIgnored) tables->release();
        gIo.smmu = nullptr; map->release();
    }
    return why;
}
// Shows our own frame buffer once, with the picture that is on screen, and goes back: proof that the plane takes the wider rows.
static bool tryWide(uint32_t width, uint32_t height) {
    const uint32_t bootStride = gCore.stride & 0xffff;
    const uint64_t bytes = (uint64_t(kWideStride) * height + PAGE_MASK) & ~uint64_t(PAGE_MASK);
    if (width * 4 > kWideStride || uint64_t(gCore.addr) + uint64_t(bootStride) * height > kWide || kWide + bytes > 0xe6200000) return false;
    IOMemoryMap *from = mapRange(gCore.addr, uint64_t(bootStride) * height), *to = mapRange(kWide, bytes);
    bool good = from && to;
    if (good) {
        for (uint32_t y = 0; y < height; ++y) {
            const volatile uint64_t *in = reinterpret_cast<const volatile uint64_t *>(from->getVirtualAddress() + uint64_t(y) * bootStride);
            volatile uint64_t *out = reinterpret_cast<volatile uint64_t *>(to->getVirtualAddress() + uint64_t(y) * kWideStride);
            for (uint32_t x = 0; x < width / 2; ++x) out[x] = in[x];
        }
        gIo.barrier();
        gCore.flip(uint32_t(kWide), kWideStride);
        good = gCore.settle();
        gCore.flipBoot();
        good = gCore.settle() && good;
        if (good) gWideBytes = bytes;
    }
    if (from) from->release();
    if (to) to->release();
    return good;
}
static void interrupt(void *) {
    if (!gCore.interrupt()) return;
    if (void (*to)(void *) = gVsyncTo) to(gVsyncContext);
}

// Once, before the display driver starts.
static void start(uint64_t bootPa, uint32_t width, uint32_t height, uint32_t bootStride) {
    const uint32_t mode = readSwitch();
    if (!mode || gStarted) return;
    gStarted = true;
    native_board_scan[0] = mode;
    IOMemoryMap *map = mapRange(kMdssBase, kMdssBytes);
    if (!map) {refuse(NoMemory); return;}
    gIo.mdss = reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress());
    const Why why = gCore.discover(bootPa, width, height, bootStride);
    for (int p = 0; p < 4 && why != BadVersion; ++p) {
        const uint32_t base = kPipes[p].base;
        native_board_scan_raw[4 * p] = gIo.rd(base + kSrc0); native_board_scan_raw[4 * p + 1] = gIo.rd(base + kSrcSize);
        native_board_scan_raw[4 * p + 2] = gIo.rd(base + kStride0); native_board_scan_raw[4 * p + 3] = gIo.rd(base + kFormat);
    }
    if (why != Fine) {refuse(why); return;}
    gFlipLock = IOSimpleLockAlloc();
    if (!gFlipLock) {refuse(NoMemory); return;}
    gKnown = true;
    native_board_scan[21] = gIo.rd(kIntf + kUnderrun);
    if (mode & ModeWide) {
        if (tryWide(width, height)) gOn = gOn | ModeWide;
        else refuse(WideFailed);
    }
    // A latch that never came once will not come later either.
    if (mode & ModeFlip && native_board_scan[2] == Fine) {
        const Why smmu = startTranslation();
        if (smmu == Fine) gOn = gOn | ModeFlip;
        else refuse(smmu);
        uint32_t packed = 0;
        if (smmu == Fine && amethyst_chosen_u32 && amethyst_chosen_u32("amethyst-scan-packed", &packed) && packed == 1) {
            native_board_packed[0] = 1;
            gLinkLock = IOLockAlloc();
            gWidth = width; gHeight = height;
            const Why ready = gLinkLock ? gCore.preparePacked() : NoMemory;
            native_board_packed[1] = ready;
            native_board_packed[2] = gCore.decoderVersion;
            for (int i = 0; i < 3; ++i) native_board_packed[3 + i] = gCore.decoderBefore[i];
        }
    }
    if (mode & ModeVsync) gOn = gOn | ModeVsync;   // attached by native_board_scan_vsync
    report();
}
}  // namespace amethyst_scan

extern "C" {
uint32_t native_board_scan_mode(void) {return amethyst_scan::gOn;}
uint32_t native_board_scan_map(unsigned slot, const uint64_t *pages, unsigned count) {
    const uint32_t iova = amethyst_scan::gOn & amethyst_scan::ModeFlip ? amethyst_scan::gCore.map(slot, pages, count) : 0;
    if (iova) native_board_scan[25] = native_board_scan[25] + 1;
    return iova;
}
// where: 0 the boot frame buffer, 1 our wide one, 2 a mapped surface.
static bool boardFlip(unsigned where, uint32_t iova, uint32_t stride, amethyst_scan::Packed packed) {
    using namespace amethyst_scan;
    if (!gKnown || (where == 1 && !(gOn & ModeWide)) || (where == 2 && !(gOn & ModeFlip))) return false;
    const IOInterruptState irq = IOSimpleLockLockDisableInterrupt(gFlipLock);
    if (where == 0) {gCore.flipBoot(); native_board_scan[20] = native_board_scan[20] + 1;}
    else {gCore.flip(where == 1 ? uint32_t(kWide) : iova, where == 1 ? kWideStride : stride, where == 2 ? packed : Packed{}); native_board_scan[19] = native_board_scan[19] + 1;}
    IOSimpleLockUnlockEnableInterrupt(gFlipLock, irq);
    return true;
}
bool native_board_scan_flip(unsigned where, uint32_t iova, uint32_t stride) {return boardFlip(where, iova, stride, {});}
bool native_board_scan_flip_packed(uint32_t iova, const uint32_t layout[3]) {return boardFlip(2, iova, 0, {layout[0], layout[1], layout[2]});}
bool native_board_scan_packed_ready(void) {
    using namespace amethyst_scan;
    native_board_packed[6] = native_board_packed[6] + 1;
    return gOn & ModeFlip && gCore.packedReady;
}
// The surface a display slot holds now.
void native_board_scan_slot(unsigned slot, uint64_t anchor) {if (slot < amethyst_scan::kSlots) __atomic_store_n(&amethyst_scan::gSlotAnchor[slot], anchor, __ATOMIC_RELEASE);}
// From the GPU client. Without a companion: is this surface shown by the display? With one: it holds the picture from now on.
int amethyst_scan_link(uint64_t anchor, IOMemoryDescriptor *companion, uint64_t bytes, const uint32_t *layout) {
    using namespace amethyst_scan;
    if (!(gOn & ModeFlip) || !gCore.packedReady) return kIOReturnUnsupported;
    if (!anchor) return kIOReturnBadArgument;
    if (!companion) {
        native_board_packed[7] = native_board_packed[7] + 1;
        for (unsigned i = 0; i < kSlots; ++i) if (__atomic_load_n(&gSlotAnchor[i], __ATOMIC_ACQUIRE) == anchor) return kIOReturnSuccess;
        return kIOReturnNotFound;
    }
    const Packed p = {layout[0], layout[1], layout[2]};
    if (!p.pixels || p.pixels & 4095 || p.pitch < gWidth * 4 || p.pitch > 0xffff || p.pitch & 255 || !p.flags || p.flags > 0xffff || layout[3] > bytes
        || bytes > kSlotBytes || uint64_t(p.pixels) + uint64_t(p.pitch) * gHeight > layout[3] || uint64_t(p.flags) * ((gHeight + 3) / 4) > p.pixels) {
        native_board_packed[9] = native_board_packed[9] + 1;
        return kIOReturnBadArgument;
    }
    int free = -1;
    IOReturn rc = kIOReturnNoSpace;
    IOMemoryDescriptor *old = nullptr;
    IOLockLock(gLinkLock);
    for (unsigned i = 0; i < kLinks; ++i) {
        if (!gLinks[i].memory) {if (free < 0) free = int(i);}
        else if (gLinks[i].anchor == anchor) {free = int(i); break;}
    }
    if (free >= 0) {
        companion->retain();
        old = gLinks[free].memory;
        gLinks[free] = {anchor, companion, p};
        native_board_packed[8] = native_board_packed[8] + 1;
        rc = kIOReturnSuccess;
    }
    IOLockUnlock(gLinkLock);
    OSSafeReleaseNULL(old);
    return rc;
}
void amethyst_scan_unlink(IOMemoryDescriptor *companion) {
    using namespace amethyst_scan;
    if (!gLinkLock || !companion) return;
    unsigned found = 0;
    IOLockLock(gLinkLock);
    for (Link &link : gLinks) if (link.memory == companion) {link = {}; ++found;}
    IOLockUnlock(gLinkLock);
    for (unsigned i = 0; i < found; ++i) companion->release();      // the caller holds its own reference
    if (found) native_board_packed[10] = native_board_packed[10] + found;
}
// The driver draws into the surface itself again (a turned screen buffer): no companion until it links a new one.
int amethyst_scan_forget(uint64_t anchor) {
    using namespace amethyst_scan;
    if (!gLinkLock || !anchor) return kIOReturnUnsupported;
    IOMemoryDescriptor *old = nullptr;
    IOLockLock(gLinkLock);
    for (Link &link : gLinks) if (link.memory && link.anchor == anchor) {old = link.memory; link = {}; break;}
    IOLockUnlock(gLinkLock);
    if (!old) return kIOReturnNotFound;
    old->release();
    native_board_packed[10] = native_board_packed[10] + 1;
    return kIOReturnSuccess;
}
// The companion of a surface, with a reference for the caller.
IOMemoryDescriptor *native_board_scan_companion(uint64_t anchor, uint32_t layout[3]) {
    using namespace amethyst_scan;
    if (!gLinkLock || !gCore.packedReady) return nullptr;
    IOMemoryDescriptor *memory = nullptr;
    IOLockLock(gLinkLock);
    for (const Link &link : gLinks) if (link.memory && link.anchor == anchor) {
        memory = link.memory; memory->retain();
        layout[0] = link.layout.pixels; layout[1] = link.layout.pitch; layout[2] = link.layout.flags;
        break;
    }
    IOLockUnlock(gLinkLock);
    return memory;
}
// native_board_packed: [0] asked for, [1] refusal (amethyst_scan::Why), [2] decoder version, [3..5] the decoder before, [6] times the driver asked
// whether it is on, [7] questions, [8] links, [9] refused links, [10] unlinked; here [11] flips, [12] flips after a decoder error, [13] the last error.
void native_board_scan_packed_stats(void) {
    using namespace amethyst_scan;
    native_board_packed[11] = gCore.packedFlips; native_board_packed[12] = gCore.packedErrors; native_board_packed[13] = gCore.packedError;
}
// 1 on screen, 0 not yet, -1 the display faults on it.
int native_board_scan_poll(void) {return amethyst_scan::gKnown ? amethyst_scan::gCore.poll() : -1;}
bool native_board_scan_settle(void) {return amethyst_scan::gKnown && amethyst_scan::gCore.settle();}
// Something went wrong: the boot loader's frame buffer again, and only that until the next boot. Slots stay mapped and wired.
void native_board_scan_fail(unsigned why) {
    using namespace amethyst_scan;
    gOn = gOn & ~(ModeWide | ModeFlip);
    refuse(Why(why));
    if (!gKnown) return;
    const IOInterruptState irq = IOSimpleLockLockDisableInterrupt(gFlipLock);
    gCore.flipBoot();
    IOSimpleLockUnlockEnableInterrupt(gFlipLock, irq);
    native_board_scan[20] = native_board_scan[20] + 1;
    gCore.dropFault();
    (void)gCore.settle();
    report();
}
// AmethystPanel.cpp, the panel asleep: stops the picture output; flips are remembered until resume. False: nothing changed. Not with the
// display's own vsync interrupt, whose loss would look like a fault.
bool native_board_scan_pause(void) {
    using namespace amethyst_scan;
    if (!gKnown || gOn & ModeVsync || gCore.held) return false;
    IOInterruptState irq = IOSimpleLockLockDisableInterrupt(gFlipLock);
    gCore.hold();
    IOSimpleLockUnlockEnableInterrupt(gFlipLock, irq);
    if (gCore.stopTiming()) return true;
    irq = IOSimpleLockLockDisableInterrupt(gFlipLock);
    gCore.release();
    IOSimpleLockUnlockEnableInterrupt(gFlipLock, irq);
    return false;
}
// The clocks run and the DSI host is on again: the newest picture, then the output. False: no frame was counted (call again after a DSI reset).
bool native_board_scan_resume(void) {
    using namespace amethyst_scan;
    if (!gKnown) return false;
    const IOInterruptState irq = IOSimpleLockLockDisableInterrupt(gFlipLock);
    if (gCore.held) gCore.release();
    IOSimpleLockUnlockEnableInterrupt(gFlipLock, irq);
    return gCore.startTiming();
}
bool native_board_scan_wide(uint64_t *address, uint32_t *stride, uint64_t *bytes) {
    using namespace amethyst_scan;
    if (!(gOn & ModeWide)) return false;
    *address = kWide; *stride = kWideStride; *bytes = gWideBytes;
    return true;
}
// Connects the vsync interrupt; to(context) is called from the interrupt handler. False: keep the timer.
bool native_board_scan_vsync(void (*to)(void *), void *context) {
    using namespace amethyst_scan;
    if (!(gOn & ModeVsync) || gVsyncTo) return false;
    Why why = gCore.quietLine();
    if (why == Fine) {
        gVsyncContext = context;
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        gVsyncTo = to;
        uint32_t gicd = 0; uint64_t router = 0;
        const int status = armcpu_spi_attach ? armcpu_spi_attach(kIntid, false, interrupt, nullptr, &gicd, &router) : -1;
        native_board_scan[22] = uint32_t(status);
        if (status) {why = AttachFailed; gVsyncTo = nullptr;}
    }
    if (why != Fine) {native_board_scan[3] = why; gOn = gOn & ~ModeVsync; report();}
    return why == Fine;
}
void native_board_scan_vsync_on(bool on) {if (amethyst_scan::gVsyncTo) amethyst_scan::gCore.vsync(on);}
void native_board_scan_vsync_lost(void) {
    using namespace amethyst_scan;
    gCore.vsync(false);
    native_board_scan[3] = gCore.masked ? Storm : NoVsync;
    gOn = gOn & ~ModeVsync;
    report();
}
void native_board_scan_vsync_stats(uint32_t *vsyncs, uint32_t *strays) {*vsyncs = amethyst_scan::gCore.vsyncs; *strays = amethyst_scan::gCore.strays;}
}
