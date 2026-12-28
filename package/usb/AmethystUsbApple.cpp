// SPDX-License-Identifier: BSD-2-Clause-Patent
// Apple's USB device stack on amethyst's DWC3 controller, high speed, device mode only. No VBUS, charge or rail access.
//
// AppleUSBXDCI drives this controller family but is abstract: an Apple SoC class below it supplies the register window, power and a few
// answers. AmethystUsbDevice is that class here. What each abstract slot means and the private fields it fills come from UniXNU/QcomDwc3
// (BSD-2-Clause-Patent, 7a21e1b), which does this on SM8550; scripts/gen-usb27-abi-d94.py found the same class in this kernelcache, and
// its code reads the same fields. OriginalUsbXdciABI.h is written by scripts/build-gop-legacy-display-27.py.
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <libkern/OSKextLib.h>
#include <libkern/OSReturn.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSMetaClass.h>
#include <mach/kmod.h>
#include "../SmmuTableLock.h"
#include "../video/AmethystVideoSmmu.h"
#include "AmethystUsbApple.h"
#include "OriginalUsbXdciABI.h"

extern kmod_info_t g_kernel_kmod_info;
extern "C" {
OSReturn OSKextRegisterBoardClasses(const char *, void (*)(void)) __attribute__((weak_import));
void amethyst_usb_apple_static_init(void) __asm__("__GLOBAL__sub_I_AmethystUsbApple.cpp");
int armcpu_spi_attach(uint32_t, bool, void (*)(void *), void *, uint32_t *, uint64_t *) __attribute__((weak_import));
int armcpu_spi_mask(uint32_t, bool) __attribute__((weak_import));
}

namespace {
constexpr uint32_t kIntid = 346 + 32;              // volcano-usb.dtsi: dwc3@a600000 interrupts <GIC_SPI 346>
constexpr uint64_t kWindow = USB_CTL_PA + 0xc000;  // the global and device registers, where Apple's class expects its base
// DWC3 registers from the controller's base
enum {Gctl = 0xc110, HwParams0 = 0xc140, HwParams6 = 0xc158, HwParams7 = 0xc15c, Usb2Phy = 0xc200, Usb3Pipe = 0xc2c0,
      Dcfg = 0xc700, Dctl = 0xc704, Dsts = 0xc70c, Dalepena = 0xc720};
// Private fields of AppleUSBXDCI
enum {FieldMap = 0x448, FieldRegisters = 0x450, FieldPeriodic = 0x58c, FieldParameters = 0x2628};

const usb_io *gIo;
volatile bool gCable;                              // a computer is on the cable and the hardware is up
struct {
    uint32_t load, powerOn, powerOff, resets, resetResult, interrupts, started;
    int cable;
} gCount;
uint32_t get(uint32_t reg) {return gIo->rd(gIo->ctx, UsbCtl, reg);}
void change(uint32_t reg, uint32_t mask, uint32_t value) {gIo->wr(gIo->ctx, UsbCtl, reg, (get(reg) & ~mask) | value);}

// ---- Memory: a stage 1 context for stream 0x40 that maps RAM to itself, Normal write-back inner shareable. Apple's driver does no cache
// maintenance, and the shared pass-through bank keeps the master's own attributes.
IOMemoryMap *gSmmuMap;
volatile uint32_t *gSmmu;
amethyst_video_smmu_domain gDomain;
void barrier() {__asm__ volatile("dsb sy" ::: "memory");}
uint32_t smmuRead(void *, uint32_t at) {return gSmmu[at / 4];}
void smmuWrite(void *, uint32_t at, uint32_t value) {barrier(); gSmmu[at / 4] = value; barrier();}
enum {CbSctlr = 0x0, CbTcr2 = 0x10, CbTtbr0 = 0x20, CbTtbr1 = 0x28, CbTcr = 0x30, CbMair0 = 0x38, CbMair1 = 0x3c, CbFsr = 0x58, CbFar = 0x60,
      CbTlbiAsid = 0x610, CbTlbSync = 0x7f0, CbTlbStatus = 0x7f4};
uint32_t bankAt(uint32_t reg) {return (gDomain.pages + gDomain.bank) * 4096 + reg;}

}  // namespace

// ---- The provider: the register window and the interrupt line, as an interrupt event source asks for them.
class AmethystUsbNub : public IOService {
    OSDeclareDefaultStructors(AmethystUsbNub)
    IOInterruptAction action;
    OSObject *owner;
    void *context;
    bool on, attached;
    static void line(void *self) {
        AmethystUsbNub *me = static_cast<AmethystUsbNub *>(self);
        gCount.interrupts++;
        if (me->action) me->action(me->owner, me->context, me, 0);
    }
    IOReturn enable(int source, bool state) {
        if (source) return kIOReturnNoInterrupt;
        on = state;
        armcpu_spi_mask(kIntid, !state);
        return kIOReturnSuccess;
    }
public:
    IOReturn getInterruptType(int source, int *type) override {
        if (source || !type) return kIOReturnNoInterrupt;
        *type = kIOInterruptTypeLevel;
        return kIOReturnSuccess;
    }
    IOReturn registerInterrupt(int source, OSObject *target, IOInterruptAction handler, void *refcon) override {
        if (source || !handler) return kIOReturnNoInterrupt;
        if (action) return kIOReturnNoResources;
        owner = target; context = refcon; action = handler;
        barrier();
        if (!attached && armcpu_spi_attach(kIntid, false, line, this, nullptr, nullptr)) {action = nullptr; return kIOReturnNoResources;}
        attached = true;
        return enable(0, false);
    }
    IOReturn unregisterInterrupt(int source) override {
        const IOReturn result = enable(source, false);
        if (!result) {barrier(); action = nullptr;}
        return result;
    }
    IOReturn enableInterrupt(int source) override {return enable(source, true);}
    IOReturn disableInterrupt(int source) override {return enable(source, false);}
};
OSDefineMetaClassAndStructors(AmethystUsbNub, IOService)

class AmethystUsbDevice : public AppleUSBXDCI {
    OSDeclareDefaultStructors(AmethystUsbDevice)
    template <typename T> T &field(size_t at) {return *reinterpret_cast<T *>(reinterpret_cast<uint8_t *>(this) + at);}
public:
    bool start(IOService *provider) override {
        IOMemoryMap *map = provider->mapDeviceMemoryWithIndex(0, kIOMapInhibitCache);
        if (!map) return false;
        field<IOMemoryMap *>(FieldMap) = map;                      // the base class owns it from here
        field<uint64_t>(FieldRegisters) = map->getVirtualAddress();
        return AppleUSBXDCI::start(provider);
    }
    bool XDCI_KEEP_CONFIGURATIONS() override {return false;}       // there is no Apple port object that chose them already
    bool XDCI_TRANSPORT_ACTIVE() override {return true;}
    // The family asks at each change, also when configd's description of the device arrives: not without a computer on the cable.
    uint32_t XDCI_DESIRED_POWER() override {return gCable ? AppleUSBXDCI::XDCI_DESIRED_POWER() : 0;}
    IOReturn XDCI_POWER_ON() override {
        gCount.powerOn++;
        usb_hw_session(gIo, 1);
        return kIOReturnSuccess;
    }
    IOReturn XDCI_POWER_OFF() override {
        usb_hw_session(gIo, 0);
        gCount.powerOff++;
        return kIOReturnSuccess;
    }
    // Event buffers, power down scale, packets per burst, periodic endpoints; the middle two are read from the hardware in the reset below.
    void XDCI_PARAMETERS() override {
        uint32_t *p = &field<uint32_t>(FieldParameters);
        p[0] = 1; p[1] = 0; p[2] = 4; p[3] = 4;
    }
    IOReturn XDCI_CONTROLLER_RESET() override {
        const IOReturn result = AppleUSBXDCI::XDCI_CONTROLLER_RESET();
        gCount.resets++;
        gCount.resetResult = (uint32_t)result;
        if (result != kIOReturnSuccess) return result;
        uint32_t *p = &field<uint32_t>(FieldParameters);
        p[1] = get(Gctl) >> 19;                                    // GCTL.PWRDNSCALE as the hardware reset left it
        change(Gctl, 3u << 12, 2u << 12);                          // PRTCAPDIR: device
        // The receive memory in 1 KiB packets, less what events and setup packets take (dwc3_gadget_setup_nump), 1 to 16.
        const uint32_t width = ((get(HwParams0) >> 8) & 0xff) | ((get(HwParams6) >> 8) & 3) << 8, bytes = (get(HwParams7) >> 16) * width / 8;
        const uint32_t packets = bytes > 40 ? (bytes - 40) / 1024 : 1;
        p[2] = packets > 16 ? 16 : packets ? packets : 1;
        // The core must not suspend the PHY: its UTMI clock also drives the unused USB 3 side.
        change(Usb2Phy, 1u << 6 | 1u << 8, 0);
        change(Usb3Pipe, 1u << 17, 0);
        change(Dcfg, 7, 0);                                        // high speed: there are no USB 3 lanes here
        return result;
    }
    uint32_t XDCI_PERIODIC_USAGE() override {return field<uint32_t>(FieldPeriodic) != 0;}
    void XDCI_PERIODIC_SET(uint32_t) override {}                   // Apple's fabric bandwidth: the vote of the boot stands
    IOReturn power(unsigned state) {return changePowerStateTo(state);}
};
OSDefineMetaClassAndStructors(AmethystUsbDevice, AppleUSBXDCI)

namespace {
AmethystUsbNub *gNub;
AmethystUsbDevice *gDevice;
}

const char *amethyst_usb_apple_map(void) {
    if (gDomain.routed) return nullptr;
    if (!gSmmu) {
        IODeviceMemory *memory = IODeviceMemory::withRange(AMETHYST_VIDEO_SMMU_BASE, AMETHYST_VIDEO_SMMU_SIZE);
        gSmmuMap = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
        if (memory) memory->release();
        if (!gSmmuMap) return "smmu window";
        gSmmu = reinterpret_cast<volatile uint32_t *>(gSmmuMap->getVirtualAddress());
    }
    static IOBufferMemoryDescriptor *table;
    if (!table) {
        table = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
            static_cast<IOOptionBits>(kIODirectionInOut) | static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous), 4096, 0xffffff000ull);
        if (table && table->prepare() != kIOReturnSuccess) {table->release(); table = nullptr;}
        if (!table) return "smmu table";
        uint64_t *entry = static_cast<uint64_t *>(table->getBytesNoCopy());
        // 64 blocks of 1 GiB at level 1: access flag, inner shareable, read and write, attribute 0. RAM starts at 2 GiB; below it a stray
        // access is a fault.
        for (uint64_t i = 0; i < 512; ++i) entry[i] = i >= 2 && i < 64 ? i << 30 | 1u << 10 | 3u << 8 | 1u << 6 | 1u : 0;
        for (uintptr_t at = reinterpret_cast<uintptr_t>(entry), end = at + 4096; at < end; at += 64) __asm__ volatile("dc cvac, %0" :: "r"(at) : "memory");
        barrier();
    }
    const uint64_t pa = table->getPhysicalSegment(0, nullptr, kIOMemoryMapperNone);
    if (!pa || (pa & 0xfff)) return "smmu table address";
    const amethyst_video_smmu_io io = {nullptr, smmuRead, smmuWrite};
    const uint16_t sid = USB_SID, mask = 0;
    SmmuTableLock lock;   // from the search to the route
    if (amethyst_video_smmu_pick(&io, &sid, &mask, 1, &gDomain)) return "smmu pick";
    const auto put = [](uint32_t reg, uint32_t value) {smmuWrite(nullptr, bankAt(reg), value);};
    const uint32_t bank = gDomain.bank;
    smmuWrite(nullptr, 0x1800 + 4 * bank, 1);                                    // CBA2R: 64-bit
    smmuWrite(nullptr, 0x1000 + 4 * bank, 1u << 16 | 0xfu << 12 | 3u << 8);      // CBAR: stage 1, stage 2 bypass keeping write-back
    put(CbTcr2, ((gDomain.id2 >> 4) & 7) | 7u << 15);                            // output size of this SMMU, no upper half
    put(CbTcr, 28u | 1u << 8 | 1u << 10 | 3u << 12 | 1u << 23);                  // 64 GiB, cacheable inner shareable walks, 4 KiB, no TTBR1
    put(CbTtbr0, (uint32_t)pa);
    put(CbTtbr0 + 4, (uint32_t)(pa >> 32) | gDomain.asid << 16);
    put(CbTtbr1, 0);
    put(CbTtbr1 + 4, gDomain.asid << 16);
    put(CbMair0, 0xff);                                                          // attribute 0: Normal write-back
    put(CbMair1, 0);
    put(CbTlbiAsid, gDomain.asid);
    put(CbTlbSync, 0);
    for (unsigned i = 0; i < 1000 && (gSmmu[bankAt(CbTlbStatus) / 4] & 1); ++i) IODelay(10);
    put(CbFsr, gSmmu[bankAt(CbFsr) / 4]);
    put(CbSctlr, 1u | 1u << 1 | 1u << 2 | 1u << 5 | 1u << 12);                   // on, TEX remap, access flag, fault reports, private ASID
    if (!(gSmmu[bankAt(CbSctlr) / 4] & 1) || gSmmu[bankAt(CbTtbr0) / 4] != (uint32_t)pa) return "smmu bank readback";
    if (amethyst_video_smmu_route(&io, &gDomain)) {put(CbSctlr, 0); return "smmu route";}
    return nullptr;
}

namespace {
int startOnce(const usb_io *io) {
    if (!OSKextRegisterBoardClasses || !armcpu_spi_attach || !armcpu_spi_mask) return -60;
    gIo = io;
    // Nothing else loads it: it has no personality of its own. This runs its constructors and those of IOUSBDeviceFamily.
    gCount.load = (uint32_t)OSKextLoadKextWithIdentifier("com.apple.driver.AppleUSBXDCI");
    if (gCount.load && gCount.load != (uint32_t)kOSKextReturnStartStopError) return -61;
    if (OSKextRegisterBoardClasses(g_kernel_kmod_info.name, amethyst_usb_apple_static_init)) return -62;
    AmethystUsbNub *nub = OSTypeAlloc(AmethystUsbNub);
    IODeviceMemory *window = IODeviceMemory::withRange(kWindow, 0x1000);
    OSArray *windows = OSArray::withCapacity(1);
    OSData *bus = OSData::withBytes("", 1);
    bool ok = nub && nub->init() && window && windows && windows->setObject(window) && bus;
    if (ok) {
        nub->setDeviceMemory(windows);
        nub->setName("usb-drd0");
        nub->setProperty("bus-number", bus);
        nub->setProperty("configuration-string", const_cast<char *>("standardMuxOnly"), sizeof "standardMuxOnly");
        nub->setProperty("u1-init-disable", true);
        nub->setProperty("u2-init-disable", true);
        ok = nub->attach(IOService::getPlatform());
    }
    OSSafeReleaseNULL(windows); OSSafeReleaseNULL(window); OSSafeReleaseNULL(bus);
    if (!ok) {OSSafeReleaseNULL(nub); return -63;}
    gNub = nub;
    nub->registerService();
    AmethystUsbDevice *device = OSTypeAlloc(AmethystUsbDevice);
    if (!device || !device->init()) {OSSafeReleaseNULL(device); return -64;}
    if (!device->attach(nub)) {device->release(); return -65;}
    if (!device->start(nub)) {device->detach(nub); device->release(); return -66;}
    gCount.started = 1;
    gDevice = device;
    return 0;
}
}
int amethyst_usb_apple_start(const usb_io *io) {
    static int result = 1;   // classes and nodes stay after a failure, so there is no second try
    if (result > 0) result = startOnce(io);
    return result;
}

int amethyst_usb_apple_cable(bool connected) {
    if (!gDevice) return 0;
    // lockdownd waits for the cable type. The family goes on the bus with configd's description of the device, off with state 0.
    IOService *resources = IOService::getResourceService();
    gCable = connected;
    if (connected) resources->setProperty("AppleUSBCableType", "USBHost");
    else resources->removeProperty("AppleUSBCableType");
    gCount.cable = gDevice->power(connected ? 4 : 0);
    for (unsigned i = 0; !connected && i < 200 && gCount.powerOff < gCount.powerOn; ++i) IOSleep(10);
    return !connected && gCount.powerOff < gCount.powerOn ? -1 : 0;
}

// Power management starts with configd's description of the device; until then the request is refused with IOPMNotYetInitialized.
void amethyst_usb_apple_poll(void) {
    if (gDevice && gCable && gCount.cable == IOPMNotYetInitialized) gCount.cable = gDevice->power(4);
}

void amethyst_usb_apple_text(char *out, size_t cap, bool live) {
    live = live && gIo;
    snprintf(out, cap, " ld=%x run=%u pm=%d on=%u/%u rst=%u/%x irq=%u cbl=%x bank=%u fsr=%x far=%x dcfg=%x dctl=%x dsts=%x eps=%x", gCount.load,
             gCount.started, gDevice ? (int)gDevice->getPowerState() : -1, gCount.powerOn, gCount.powerOff, gCount.resets, gCount.resetResult,
             gCount.interrupts, gCount.cable, gDomain.bank, gDomain.routed ? gSmmu[bankAt(CbFsr) / 4] : 0, gDomain.routed ? gSmmu[bankAt(CbFar) / 4] : 0,
             live ? get(Dcfg) : 0, live ? get(Dctl) : 0, live ? get(Dsts) : 0, live ? get(Dalepena) : 0);
}
