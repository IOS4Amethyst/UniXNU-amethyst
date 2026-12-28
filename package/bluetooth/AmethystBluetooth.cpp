/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* amethyst's Bluetooth: the WCN6750's controller on QUPv3 wrapper 1 SE4, driven by drivers/QcaBluetooth (Linux btqca.c for QCA_WCN6750). From
 * rootstockos/UniXNU-asteroids a3683b0 package/BluetoothProbe.cpp (same SoC and radio chip; itself from UniXNU-sheng), changed to run in stages,
 * to start only behind a settled Wi-Fi, and to keep off everything the two radios share.
 *
 * Switch: u32 "amethyst-bt" in /chosen, or the boot argument bt=N, which wins. Off without them. AmethystBtPolicy.h lists the stages; 1 only reads.
 *
 * What it never touches: WL_EN (GPIO 44), the rails (the Wi-Fi driver's votes, TCS 0), the AOSS mailbox, the IPCC, the PMICs, and the clocks of
 * wrapper 1 that audio and haptics use. Its own: BT_EN (GPIO 53), UART pins 48-51, SE4, SMMU stream 0x23 (volcano-bt.dtsi, volcano-qupv3.dtsi).
 * The radio's address is never logged. */
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <libkern/c++/OSData.h>
#include <kern/thread.h>
#include <kern/clock.h>
#include <pexpert/pexpert.h>
#include <sys/errno.h>
#include "qbt.h"
#include "qbt_geni.h"
#include "qbt_transport.h"
#include "AmethystBtPolicy.h"
#include "AmethystBtUart.h"
#include "../BluetoothFirmware.h"
#include "../wifi/SmmuBypass.h"
#include "../SmmuTableLock.h"
extern "C" {
#include "../wifi/QcomSmem.h"
}

extern "C" int armcpu_spi_attach(uint32_t, bool, void (*)(void *), void *, uint32_t *, uint64_t *);
extern "C" int armcpu_spi_mask(uint32_t, bool);
extern "C" volatile int32_t native_wpss_stats[16] __attribute__((weak_import));
extern "C" volatile int32_t native_wlan_stats[16] __attribute__((weak_import));
extern "C" volatile int32_t amethyst_audio_ioa2[16] __attribute__((weak_import));
extern "C" volatile int32_t native_audio_stats[16] __attribute__((weak_import));
extern "C" {
volatile uint64_t native_bluetooth_stats[32];   // BootLog.c [bluetooth] and [bluetooth uart]
volatile uint32_t native_bluetooth_processes[4];   // BootLog.c [bluetooth proc]: bluetoothd's pid and starts, BlueTool's pid and starts
// Filled before launchd by patches/xnu/native-bluetooth-runtime-mounts.patch: files, library stage and status, executables stage and status, device.
volatile int32_t native_bluetooth_runtime_state[6] = {0, 0, 0, 0, 0, -1};
void proc_iterate(unsigned, int (*)(struct proc *, void *), void *, int (*)(struct proc *, void *), void *);
int proc_pid(struct proc *);
const char *proc_best_name(struct proc *);
}

namespace {
struct Region {IOMemoryMap *map; volatile uint32_t *va;};
enum {SourceNone = 0, SourceSerial = 1, SourceChosen = 2, SourceController = 3};
struct Bluetooth {
    Region gcc, uart, wrapper, tlmm, smmu;
    IOService *radio;
    IOBufferMemoryDescriptor *dma;
    struct smmu_plan domain;
    uint64_t dmaAddress;
    struct qbt_geni geni;
    struct qbt *core;
    uint32_t pending, powerRequest, started, publishing, dead;
    unsigned stage, baud, source;
    uint8_t address[6];
    bool powered, clocked, irq, service, loopback, transport;
    uint8_t loop[16];
    unsigned loopLength;
} bt;

constexpr unsigned kWlEnable = 44, kSwCtrl = 45, kCts = 48, kRts = 49, kTx = 50, kRx = 51, kBtEnable = 53;
// TLMM configuration: pull bits 0-1 (1 down, 3 up), function bits 2-5, drive bits 6-8 (0: 2 mA), output enable bit 9.
constexpr uint32_t kEnablePin = 1u << 9 | 1u;                                       // bt_en_sleep: output, pull-down
struct UartPin {unsigned gpio; uint32_t active, idle;};
constexpr UartPin kUartPins[] = {{kCts, 1u << 2, 0}, {kRts, 1u << 2 | 1, 1}, {kTx, 1u << 2 | 3, 3}, {kRx, 1u << 2, 1}};   // volcano-pinctrl.dtsi:1153
constexpr uint32_t kDmaBytes = 16384;
constexpr uint64_t kSecond = 1000000000ull;

// One plain load or store for each register access: the hypervisor emulates the SMMU's registers and takes no other form.
uint32_t load(volatile uint32_t *p) {uint32_t v; __asm__ volatile("ldr %w0, [%1]" : "=r"(v) : "r"(p) : "memory"); return v;}
void store(volatile uint32_t *p, uint32_t v) {__asm__ volatile("str %w0, [%1]\n dsb sy" :: "r"(v), "r"(p) : "memory");}

bool map(Region &r, uint64_t base, size_t bytes) {
    if (r.va) return true;
    IODeviceMemory *memory = IODeviceMemory::withRange(base, bytes);
    r.map = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    if (memory) memory->release();
    r.va = r.map ? reinterpret_cast<volatile uint32_t *>(r.map->getVirtualAddress()) : nullptr;
    return r.va != nullptr;
}
uint64_t nowNs(void *) {uint64_t ns; absolutetime_to_nanoseconds(mach_absolute_time(), &ns); return ns;}
void wake(void *) {__atomic_store_n(&bt.pending, 1u, __ATOMIC_RELEASE); thread_wakeup((event_t)&bt.pending);}
void waitUntil(void *, uint64_t deadline) {
    if (__atomic_exchange_n(&bt.pending, 0u, __ATOMIC_ACQ_REL)) return;
    if (deadline == UINT64_MAX) assert_wait((event_t)&bt.pending, THREAD_UNINT);
    else {uint64_t at; nanoseconds_to_absolutetime(deadline, &at); assert_wait_deadline((event_t)&bt.pending, THREAD_UNINT, at);}
    if (__atomic_exchange_n(&bt.pending, 0u, __ATOMIC_ACQ_REL)) clear_wait(current_thread(), THREAD_AWAKENED);
    else thread_block(THREAD_CONTINUE_NULL);
}
uint32_t uartRd(void *, uint32_t r) {return load(bt.uart.va + r / 4);}
void uartWr(void *, uint32_t r, uint32_t v) {store(bt.uart.va + r / 4, v);}
uint32_t gccRd(void *, uint32_t r) {return load(bt.gcc.va + r / 4);}
void gccWr(void *, uint32_t r, uint32_t v) {store(bt.gcc.va + r / 4, v);}
void delayUs(void *, unsigned us) {IODelay(us);}
const struct amethyst_bt_gcc kGcc = {nullptr, gccRd, gccWr, delayUs};
uint32_t smmuRd(void *, unsigned r) {return load(bt.smmu.va + r / 4);}
void smmuWr(void *, unsigned r, uint32_t v) {store(bt.smmu.va + r / 4, v);}
const struct smmu_io kSmmuIo = {nullptr, smmuRd, smmuWr};
uint32_t pinIn(unsigned gpio) {return load(bt.tlmm.va + (gpio * 4096 + 4) / 4) & 1;}
void pinOut(unsigned gpio, bool high) {store(bt.tlmm.va + (gpio * 4096 + 4) / 4, high ? 2 : 0);}
void pinConfig(unsigned gpio, uint32_t v) {store(bt.tlmm.va + gpio * 4096 / 4, v);}
void barrier(void *) {__asm__ volatile("dsb sy" ::: "memory");}
// Cached RAM behind the pass-through bank, kept clean by hand as the board's other DMA paths do.
void dmaSync(void *, const struct qbt_dma_buffer *buffer, size_t bytes, bool device, bool tx) {
    if (bytes && (device || !tx)) {
        uint64_t ctr;
        __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
        const size_t line = 4u << ((ctr >> 16) & 15);
        uintptr_t at = reinterpret_cast<uintptr_t>(buffer->bytes) & ~(line - 1);
        const uintptr_t end = reinterpret_cast<uintptr_t>(buffer->bytes) + bytes;
        for (; at < end; at += line) __asm__ volatile("dc civac, %0" :: "r"(at) : "memory");
    }
    barrier(nullptr);
}
void irqMask(void *, bool masked) {if (bt.irq) (void)armcpu_spi_mask(AMETHYST_BT_UART_INTID, masked);}
void uartIrq(void *) {qbt_geni_irq(&bt.geni);}

size_t uartRx(void *, const uint8_t *bytes, size_t n) {
    if (!bt.loopback) return qbt_receive(bt.core, bytes, n);
    const size_t room = sizeof bt.loop - bt.loopLength, count = n < room ? n : room;
    memcpy(bt.loop + bt.loopLength, bytes, count);
    bt.loopLength += (unsigned)count;
    return n;
}
size_t stackRx(void *, const uint8_t *bytes, size_t n) {return bt.transport ? qbt_transport_receive(bytes, (uint32_t)n) : n;}
size_t uartWrite(void *, const uint8_t *p, size_t n) {return qbt_geni_write(&bt.geni, p, n);}
bool uartDrained(void *) {return qbt_geni_drained(&bt.geni);}
int uartFlow(void *, bool on) {qbt_geni_set_flow(&bt.geni, on); return 0;}
// The controller may sleep, but the UART's clock stays on: its receive interrupt is then the wake source, and no shared clock vote or TLMM
// interrupt changes while Wi-Fi, audio and haptics run. The cost is SE4's clock staying on while Bluetooth is on.
int uartClock(void *, bool) {return bt.clocked ? 0 : -EIO;}
void pump(void *) {
    if (bt.geni.state == QBT_GENI_OFF) return;
    if (qbt_geni_service(&bt.geni)) wake(nullptr);
    if (bt.geni.state == QBT_GENI_FAILED) qbt_fail(bt.core, bt.geni.error);
}
int quiesce() {
    const uint64_t end = nowNs(nullptr) + 40000000ull;
    for (;;) {
        const int e = qbt_geni_quiesce(&bt.geni);
        if (!e) return 0;
        if (e != -EINPROGRESS && e != -EBUSY) return e;
        pump(nullptr);
        if (bt.geni.state == QBT_GENI_STOPPED) return 0;
        const uint64_t t = nowNs(nullptr);
        if (t >= end) return -ETIMEDOUT;
        uint64_t next = qbt_geni_deadline(&bt.geni);
        if (next > t + 1000000ull) next = t + 1000000ull;
        waitUntil(nullptr, next);
    }
}
int setRate(void *, uint32_t baud) {
    uint32_t hz = 0;
    int e = quiesce();
    if (!e) e = amethyst_bt_uart_source(&kGcc, baud, &hz);
    if (!e) e = qbt_geni_set_rate(&bt.geni, baud, hz, 16);
    if (!e) e = qbt_geni_resume(&bt.geni);
    if (!e) bt.baud = baud;
    return e;
}
void *allocate(void *, size_t n) {return IOMallocData(n);}
void release(void *, void *p, size_t n) {IOFreeData(p, n);}
int firmwareGet(void *, const char *name, const uint8_t **data, size_t *size) {
    uint8_t *bytes = nullptr;
    const int e = sheng_bt_firmware_read(name, &bytes, size);
    *data = bytes;
    return -e;
}
void firmwarePut(void *, const uint8_t *data, size_t size) {sheng_bt_firmware_release(const_cast<uint8_t *>(data), size);}
void logLine(void *, int, const char *line) {printf("[bluetooth] %s\n", line);}

// A number that belongs to this phone: the chip serial the boot loader leaves in SMEM (read only), or the image's --unique-chip-id, which is
// the owner's choice at build time. Neither is logged. Its own read-only window: the drivers that also map SMEM start later than launchd may.
unsigned chooseAddress(uint8_t out[6]) {
    unsigned source = SourceNone;
    IODeviceMemory *memory = IODeviceMemory::withRange(0x81d00000, 0x200000);
    IOMemoryMap *window = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache | kIOMapReadOnly) : nullptr;
    if (window) {
        const QcomSmem smem = {reinterpret_cast<volatile uint8_t *>(window->getVirtualAddress()), 0x200000};
        QcomSmemPartition global;
        uint32_t at = 0, size = 0;
        if (smem.base && !qcom_smem_partition(&smem, QCOM_SMEM_HOST_GLOBAL, QCOM_SMEM_HOST_GLOBAL, &global) &&
            !qcom_smem_find(&smem, &global, AMETHYST_SOCINFO_ITEM, &at, &size) && !(at & 3) && size >= 4 &&
            amethyst_bt_socinfo_ok(qcom_smem_read32(&smem, at), size)) {
            const uint32_t serial = qcom_smem_read32(&smem, at + AMETHYST_SOCINFO_SERIAL);
            if (amethyst_bt_address(reinterpret_cast<const uint8_t *>(&serial), sizeof serial, out)) source = SourceSerial;
        }
        window->release();
    }
    if (memory) memory->release();
    if (source) return source;
    if (IORegistryEntry *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane)) {
        OSData *id = OSDynamicCast(OSData, chosen->getProperty("unique-chip-id"));
        if (id && amethyst_bt_address(static_cast<const uint8_t *>(id->getBytesNoCopy()), id->getLength(), out)) source = SourceChosen;
        chosen->release();
    }
    return source;
}
// What bluetoothd and MobileGestalt read: /chosen mac-address-bluetooth0, /arm-io/bluetooth, and a service of that name. Made at run time and only
// at stage 5, so the device tree of every other boot is unchanged. First before launchd, since bluetoothd looks once, at its start; again with
// the address the controller really uses.
bool publish(const uint8_t address[6]) {
    while (__atomic_exchange_n(&bt.publishing, 1u, __ATOMIC_ACQUIRE)) IOSleep(1);
    static const uint32_t encoding = 1, speed = 3200000;
    static const char type[] = "bluetooth";
    IORegistryEntry *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane);
    IORegistryEntry *node = IORegistryEntry::fromPath("/arm-io/bluetooth", gIODTPlane);
    if (!node) {
        IORegistryEntry *parent = IORegistryEntry::fromPath("/arm-io", gIODTPlane);
        node = new IORegistryEntry;
        if (node && (!node->init() || !parent)) OSSafeReleaseNULL(node);
        if (node) {
            node->setName(type);
            if (!node->attachToParent(parent, gIODTPlane)) OSSafeReleaseNULL(node);
        }
        OSSafeReleaseNULL(parent);
    }
    void *bytes = const_cast<uint8_t *>(address);
    auto describe = [&](IORegistryEntry *e) {
        return e->setProperty("device_type", const_cast<char *>(type), sizeof type) &&
               e->setProperty("transport-encoding", const_cast<uint32_t *>(&encoding), 4) &&
               e->setProperty("transport-speed", const_cast<uint32_t *>(&speed), 4) && e->setProperty("local-mac-address", bytes, 6);
    };
    bool ok = chosen && node && chosen->setProperty("mac-address-bluetooth0", bytes, 6) && describe(node);
    if (ok && !bt.radio) {
        IOService *radio = new IOService, *provider = IOService::getPlatform();
        ok = radio && provider && radio->init();
        if (ok) {radio->setName(type); ok = describe(radio) && radio->attach(provider);}
        if (ok) {bt.radio = radio; radio->registerService();}
        else OSSafeReleaseNULL(radio);
    } else if (ok) ok = describe(bt.radio);
    OSSafeReleaseNULL(chosen);
    OSSafeReleaseNULL(node);
    __atomic_store_n(&bt.publishing, 0u, __ATOMIC_RELEASE);
    return ok;
}

unsigned pins() {
    static const uint8_t list[] = {kWlEnable, kSwCtrl, kCts, kRts, kTx, kRx, kBtEnable};
    unsigned bits = 0;
    for (unsigned i = 0; i < sizeof list; ++i) bits |= pinIn(list[i]) << i;
    return bits;
}
// Waits for Wi-Fi (AmethystBtPolicy.h amethyst_bt_gate), at most five minutes.
int gate(bool wait) {
    unsigned wifi = 0, audio = 0;
    PE_parse_boot_argn("wifi", &wifi, sizeof wifi);
    PE_parse_boot_argn("amethyst-audio", &audio, sizeof audio);
    const uint64_t end = nowNs(nullptr) + (wait ? 300 * kSecond : 0);
    for (;;) {
        const int wpss = &native_wpss_stats ? native_wpss_stats[0] : 0, wlan = &native_wlan_stats ? native_wlan_stats[0] : 0;
        const int rails = &native_wlan_stats ? native_wlan_stats[1] : 0;
        const bool busy = (audio & 7) && &amethyst_audio_ioa2 && !amethyst_audio_ioa2[0] && !(&native_audio_stats && native_audio_stats[0] < 0 && native_audio_stats[0] > -5);
        const int g = amethyst_bt_gate(wifi, wpss, wlan, rails, pinIn(kWlEnable), busy);
        if (g == AmethystBtGo) return 0;
        if (g == AmethystBtNoWifi) return -ENETDOWN;
        if (g == AmethystBtNoRails) return -EPWROFF;
        if (g == AmethystBtNoWlanEnable) return -ENXIO;
        if (nowNs(nullptr) >= end) return -EBUSY;
        IOSleep(250);
    }
}
// Stage 1: only loads. The UART's and the wrapper's own registers are read only when the clocks are found running.
int survey() {
    if (!map(bt.gcc, 0x100000, 0x80000) || !map(bt.tlmm, 0xf100000, 0x60000) || !map(bt.uart, AMETHYST_BT_UART_BASE, 0x4000) ||
        !map(bt.wrapper, AMETHYST_BT_QUP_BASE, 0x2000) || !map(bt.smmu, 0x15000000, 0xd0000)) return -ENOMEM;
    native_bluetooth_stats[13] = gccRd(nullptr, AMETHYST_GCC_VOTE);
    const bool clocked = amethyst_bt_uart_clocked(&kGcc);
    if (clocked) {native_bluetooth_stats[11] = uartRd(nullptr, 0x68); native_bluetooth_stats[12] = load(bt.wrapper.va + 1);}
    const unsigned level = pins();
    // Every name btqca.c can ask for: ROM versions are one byte. Bit 0 a patch file, bit 1 an NVM file, good ones only.
    unsigned files = 0, patches = 0, nvms = 0;
    for (unsigned rom = 0; rom < 256; ++rom) {
        static const char *const forms[] = {"qca/msbtfw%02x.mbn", "qca/msbtfw%02x.tlv", "qca/msnv%02x.bin"};
        for (unsigned i = 0; i < 3; ++i) {
            char name[32];
            uint8_t *data = nullptr;
            size_t size = 0;
            snprintf(name, sizeof name, forms[i], rom);
            const int e = sheng_bt_firmware_read(name, &data, &size);
            if (e == ENOENT) continue;
            printf("[bluetooth survey] %s: %s, %u bytes\n", name, e ? "refused" : "ok", (unsigned)size);
            if (e) continue;
            sheng_bt_firmware_release(data, size);
            files |= i == 2 ? 2 : 1;
            ++(i == 2 ? nvms : patches);
        }
    }
    bt.source = chooseAddress(bt.address);
    // The plan for a stand-in buffer at the bottom of memory; only the stream table matters here.
    const struct smmu_plan plan = smmu_plan_bypass(&kSmmuIo, AMETHYST_BT_SID, 0x80000000ull, kDmaBytes);
    const int g = gate(false);
    native_bluetooth_stats[30] = level | files << 8 | bt.source << 12;
    native_bluetooth_stats[31] = (uint32_t)-g;
    printf("[bluetooth survey] pins wl_en=%u sw_ctrl=%u cts=%u rts=%u tx=%u rx=%u bt_en=%u cfg bt_en=%x cts=%x rts=%x tx=%x rx=%x\n", level & 1,
           level >> 1 & 1, level >> 2 & 1, level >> 3 & 1, level >> 4 & 1, level >> 5 & 1, level >> 6 & 1, load(bt.tlmm.va + kBtEnable * 1024),
           load(bt.tlmm.va + kCts * 1024), load(bt.tlmm.va + kRts * 1024), load(bt.tlmm.va + kTx * 1024), load(bt.tlmm.va + kRx * 1024));
    printf("[bluetooth survey] votes=%x pll=%x branch=%x rcg=%x/%x clocked=%u fw=%llx qup=%llx\n", gccRd(nullptr, AMETHYST_GCC_VOTE),
           gccRd(nullptr, 0), gccRd(nullptr, AMETHYST_GCC_S4_CBCR), gccRd(nullptr, AMETHYST_GCC_S4_RCG), gccRd(nullptr, AMETHYST_GCC_S4_RCG + 4),
           clocked, native_bluetooth_stats[11], native_bluetooth_stats[12]);
    printf("[bluetooth survey] wpss=%d wlan=%d rails=%x gate=%d smmu slot=%u bank=%u reuse=%d %s patches=%u nvms=%u address source=%u\n",
           &native_wpss_stats ? native_wpss_stats[0] : 0, &native_wlan_stats ? native_wlan_stats[0] : 0,
           &native_wlan_stats ? native_wlan_stats[1] : 0, g, plan.slot, plan.bank, plan.reuse, plan.error ? plan.error : "ok", patches, nvms, bt.source);
    return 0;
}

int stopEngine() {
    irqMask(nullptr, true);
    uartWr(nullptr, 0xe1c, 0);
    if ((uartRd(nullptr, 0x40) & 0x1001) || (uartRd(nullptr, 0xe40) & 3)) {
        uartWr(nullptr, 0x604, 2);
        uartWr(nullptr, 0x634, 2);
        unsigned i = 0;
        for (; i < 1000 && (uartRd(nullptr, 0x40) & 0x1001); ++i) IODelay(1);
        if (i == 1000) return -ETIMEDOUT;
        uartWr(nullptr, 0xc58, 1);
        uartWr(nullptr, 0xd58, 1);
        for (i = 0; i < 1000 && (uartRd(nullptr, 0xe40) & 3); ++i) IODelay(1);
        if (i == 1000) return -ETIMEDOUT;
    }
    static const uint32_t clears[] = {0x618, 0x648, 0xc44, 0xd44};
    for (uint32_t r : clears) uartWr(nullptr, r, UINT32_MAX);
    bt.geni.state = QBT_GENI_OFF;
    bt.geni.rx_busy = bt.geni.tx_busy = false;
    return 0;
}
int prepareEngine() {
    uint8_t *bytes = static_cast<uint8_t *>(bt.dma->getBytesNoCopy());
    const struct qbt_dma_buffer tx = {bytes, bt.dmaAddress, QBT_GENI_TX_SIZE};
    struct qbt_dma_buffer rx[QBT_GENI_RX_COUNT];
    for (unsigned i = 0; i < QBT_GENI_RX_COUNT; ++i) {
        const uint32_t at = QBT_GENI_TX_SIZE + i * QBT_GENI_RX_SIZE;
        rx[i] = {bytes + at, bt.dmaAddress + at, QBT_GENI_RX_SIZE};
    }
    const struct qbt_geni_ops ops = {nullptr, uartRd, uartWr, barrier, dmaSync, nowNs, irqMask, wake, uartRx};
    uint32_t hz = 0;
    int e = qbt_geni_prepare(&bt.geni, &ops, &tx, rx);
    if (!e) e = amethyst_bt_uart_source(&kGcc, 115200, &hz);
    if (!e) e = qbt_geni_set_rate(&bt.geni, 115200, hz, 16);
    if (!e) bt.baud = 115200;
    return e;
}
// Stage 2's test: the engine's internal loopback proves clock, DMA, SMMU stream and interrupt with the chip still off.
int loopback() {
    static const uint8_t pattern[16] = {0x01, 0x55, 0xaa, 0x00, 0xff, 0x04, 0x0e, 0x7e, 0x81, 0x42, 0x24, 0x18, 0x10, 0x20, 0x40, 0x80};
    uartWr(nullptr, 0x22c, 3);
    bt.loopback = true;
    bt.loopLength = 0;
    int e = qbt_geni_start(&bt.geni);
    if (!e && qbt_geni_write(&bt.geni, pattern, sizeof pattern) != sizeof pattern) e = -EIO;
    const uint64_t end = nowNs(nullptr) + 100000000ull;
    while (!e && bt.loopLength < sizeof pattern && nowNs(nullptr) < end) {
        if (!qbt_geni_service(&bt.geni)) IOSleep(1);
        if (bt.geni.state != QBT_GENI_RUN) e = -EIO;
    }
    const bool match = bt.loopLength == sizeof pattern && !memcmp(bt.loop, pattern, sizeof pattern);
    printf("[bluetooth] loopback received=%u match=%u irq=%llu result=%d\n", bt.loopLength, match, bt.geni.stats.interrupts, e);
    if (!e && !match) e = -EILSEQ;
    const int stopped = stopEngine();
    bt.loopback = false;
    uartWr(nullptr, 0x22c, 0);
    if (!e) e = stopped;
    return e ? e : prepareEngine();
}
int engineOn() {
    native_bluetooth_stats[14] = 2;
    const IOOptionBits options = static_cast<IOOptionBits>(kIODirectionInOut) | static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous) |
                                 static_cast<IOOptionBits>(kIOMemoryMapperNone);
    if (!bt.dma) bt.dma = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, options, kDmaBytes, 16384);
    if (!bt.dma) return -ENOMEM;
    if (!bt.dmaAddress) {
        IOByteCount run = 0;
        const uint64_t pa = bt.dma->getPhysicalSegment(0, &run, kIOMemoryMapperNone);
        if (!pa || run < kDmaBytes) return -EIO;
        SmmuTableLock lock;
        bt.domain = smmu_plan_bypass(&kSmmuIo, AMETHYST_BT_SID, pa, kDmaBytes);
        const char *error = smmu_configure_bypass(&kSmmuIo, &bt.domain, AMETHYST_BT_SID);
        lock.release();
        if (error) {printf("[bluetooth] smmu slot=%u bank=%u: %s\n", bt.domain.slot, bt.domain.bank, error); return -EFAULT;}
        bt.dmaAddress = pa;
    }
    native_bluetooth_stats[14] = 3;
    int e = amethyst_bt_uart_clock(&kGcc, true);
    if (e) return e;
    bt.clocked = true;
    native_bluetooth_stats[11] = uartRd(nullptr, 0x68);
    native_bluetooth_stats[12] = load(bt.wrapper.va + 1);
    native_bluetooth_stats[13] = gccRd(nullptr, AMETHYST_GCC_VOTE);
    if ((native_bluetooth_stats[11] >> 8 & 255) != 2) return -ENOTSUP;   // the UART microcode, loaded by the firmware before XNU
    e = stopEngine();
    if (!e) e = prepareEngine();
    if (!e && !bt.irq) {
        if (armcpu_spi_attach(AMETHYST_BT_UART_INTID, false, uartIrq, nullptr, nullptr, nullptr)) return -ENOSPC;
        bt.irq = true;
        irqMask(nullptr, true);
    }
    return e ? e : loopback();
}
int powerOn() {
    if (bt.powered) return 0;
    int e = gate(false);
    if (e) return e;
    bt.powered = true;
    e = engineOn();
    if (e || bt.stage < AmethystBtIdentify) return e;
    // btpower.c:745-925 with WL_EN high: BT_EN low 50 ms, high, 50 ms. The UART's pins join once the controller has left reset.
    native_bluetooth_stats[14] = 4;
    for (const UartPin &p : kUartPins) pinConfig(p.gpio, p.idle);
    pinOut(kBtEnable, false);
    pinConfig(kBtEnable, kEnablePin);
    IOSleep(100);
    pinOut(kBtEnable, true);
    IOSleep(60);
    printf("[bluetooth] enabled: pins=%x (wl_en, sw_ctrl, cts, rts, tx, rx, bt_en)\n", pins());
    for (const UartPin &p : kUartPins) pinConfig(p.gpio, p.active);
    e = qbt_geni_start(&bt.geni);
    if (e) return e;
    native_bluetooth_stats[14] = 5;
    if (bt.stage == AmethystBtIdentify) return qbt_identify(bt.core);
    native_bluetooth_stats[14] = 6;
    e = qbt_boot(bt.core, 3200000, bt.address);
    if (e) return e;
    struct qbt_info info;
    qbt_get_info(bt.core, &info);
    if (info.own_address) bt.source = SourceController;
    if (bt.stage >= AmethystBtStack && !publish(info.address)) return -ENODEV;
    native_bluetooth_stats[14] = 7;
    return 0;
}
int powerOff() {
    if (!bt.powered) return 0;
    int e = 0;
    qbt_set_service(bt.core, false);
    bt.service = false;
    if (bt.stage >= AmethystBtIdentify) {
        if (bt.geni.state == QBT_GENI_RUN) e = qbt_shutdown(bt.core);
        if (bt.geni.state == QBT_GENI_RUN) (void)quiesce();
        pinOut(kBtEnable, false);
        pinConfig(kBtEnable, kEnablePin);
        for (const UartPin &p : kUartPins) pinConfig(p.gpio, p.idle);
        IOSleep(100);
    }
    // A DMA engine that will not stop keeps its clock, and its buffer stays allocated for the boot either way.
    const int stopped = bt.clocked ? stopEngine() : 0;
    if (bt.clocked && !stopped) {(void)amethyst_bt_uart_clock(&kGcc, false); bt.clocked = false;}
    bt.powered = false;
    return e ? e : stopped;
}

int requestPower(void *, bool on) {
    if (__atomic_load_n(&bt.dead, __ATOMIC_ACQUIRE)) return ENXIO;
    const uint32_t want = on ? 1u : 2u;
    uint32_t expected = 0;
    // The same request twice is one request.
    if (!__atomic_compare_exchange_n(&bt.powerRequest, &expected, want, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE) && expected != want) return EBUSY;
    wake(nullptr);
    return 0;
}
void counters() {
    struct qbt_stats s;
    qbt_get_stats(bt.core, &s);
    volatile uint64_t *b = native_bluetooth_stats;
    b[2] = bt.baud; b[3] = s.tx_bytes; b[4] = s.rx_bytes; b[5] = bt.geni.stats.interrupts; b[6] = s.timeouts; b[7] = s.sleep_ind;
    b[8] = bt.domain.slot; b[9] = bt.domain.bank;
    b[15] = bt.geni.stats.line_errors; b[16] = bt.geni.stats.dma_errors;
    b[20] = (unsigned)bt.powered | (unsigned)bt.clocked << 2 | bt.stage << 4;
    b[21] = bt.source;
    for (unsigned i = 0; i < 4; ++i) b[22 + i] = bt.geni.fault_irq[i];
    b[26] = s.malformed; b[27] = s.unmatched_events; b[28] = bt.geni.stats.rx_dma; b[29] = bt.geni.stats.tx_dma;
}
void result(bool on, int error) {
    struct qbt_info info;
    qbt_get_info(bt.core, &info);
    native_bluetooth_stats[17] = info.product;
    native_bluetooth_stats[18] = info.soc;
    native_bluetooth_stats[19] = (uint32_t)info.rom << 16 | info.patch;
    native_bluetooth_stats[0] = error ? 3 : bt.powered ? 2 : 1;
    native_bluetooth_stats[1] = (uint64_t)(int64_t)error;
    counters();
    if (bt.transport) qbt_transport_power_result(on, error < 0 ? -error : error, info.firmware, info.baud);
    printf("[bluetooth] stage=%u power=%u result=%d phase=%llu baud=%u soc=%x rom=%x patch=%x\n", bt.stage, on, error, native_bluetooth_stats[14],
           bt.baud, info.soc, info.rom, info.patch);
}
void serve() {
    uint64_t health = 0, closeAt = 0;
    for (;;) {
        const uint32_t command = __atomic_exchange_n(&bt.powerRequest, 0u, __ATOMIC_ACQ_REL);
        if (command) {
            int e = command == 1 ? powerOn() : powerOff();
            if (e && command == 1) (void)powerOff();
            result(command == 1, e);
            closeAt = 0;
        }
        uint64_t t = nowNs(nullptr);
        if (bt.powered) {
            pump(nullptr);
            const bool active = bt.transport && qbt_transport_active();
            if (active != bt.service) {qbt_set_service(bt.core, active); bt.service = active; closeAt = active ? 0 : t + kSecond / 2;}
            static uint8_t tx[2048];
            size_t room = active ? qbt_transmit_capacity(bt.core) : 0;
            if (room > sizeof tx) room = sizeof tx;
            if (room) if (const uint32_t n = qbt_transport_tx_take(tx, (uint32_t)room)) (void)qbt_transmit(bt.core, tx, n);
            qbt_step(bt.core);
            struct qbt_info info;
            qbt_get_info(bt.core, &info);
            const bool broken = info.state == 3 || bt.geni.state == QBT_GENI_FAILED;
            // A client that came back in the meantime keeps the controller; later ones find it off and start it.
            if (closeAt && t >= closeAt && !broken && !qbt_transport_release()) closeAt = t + kSecond / 2;
            if (broken || (closeAt && t >= closeAt)) {
                const int error = info.state == 3 ? info.error : bt.geni.error;
                (void)powerOff();
                result(false, error);
                closeAt = 0;
            }
        }
        t = nowNs(nullptr);
        if (t >= health) {counters(); health = t + kSecond;}
        uint64_t next = health;
        if (bt.powered) {
            const uint64_t core = qbt_deadline(bt.core), geni = qbt_geni_deadline(&bt.geni);
            if (core < next) next = core;
            if (geni < next) next = geni;
            if (closeAt && closeAt < next) next = closeAt;
        }
        if (!next) {thread_yield_to_preemption(); continue;}
        waitUntil(nullptr, next);
    }
}
// Ends a start that will not be tried again, and wakes whoever waits for it.
void giveUp(int e) {
    native_bluetooth_stats[0] = 3;
    native_bluetooth_stats[1] = (uint64_t)(int64_t)e;
    __atomic_store_n(&bt.dead, 1u, __ATOMIC_RELEASE);
    if (bt.transport) qbt_transport_power_result(true, e < 0 ? -e : e, "", 0);
    printf("[bluetooth] stage=%u gave up, result=%d\n", bt.stage, e);
}
bool openTransport() {
    const struct qbt_transport_ops transport = {nullptr, wake, requestPower};
    const int e = qbt_transport_init(&transport);
    return !e || e == EALREADY;
}
int processSeen(struct proc *process, void *found) {
    static const char *const names[] = {"bluetoothd", "BlueTool"};
    const char *name = proc_best_name(process);
    for (unsigned i = 0; name && i < 2; ++i) if (!strcmp(name, names[i])) static_cast<uint32_t *>(found)[i] = (uint32_t)proc_pid(process);
    return 0;
}
// For the boot log only: are the two programs there, and how often did they start (as seen every two seconds)?
void processWatch(void *, wait_result_t) {
    thread_set_thread_name(current_thread(), "bluetooth-procs");
    for (;;) {
        uint32_t found[2] = {0, 0};
        proc_iterate(1u | 4u, processSeen, found, nullptr, nullptr);   // PROC_ALLPROCLIST | PROC_NOWAITTRANS
        for (unsigned i = 0; i < 2; ++i) {
            if (found[i] && found[i] != native_bluetooth_processes[i * 2]) native_bluetooth_processes[i * 2 + 1] = native_bluetooth_processes[i * 2 + 1] + 1;
            native_bluetooth_processes[i * 2] = found[i];
        }
        IOSleep(2000);
    }
}
void worker(void *, wait_result_t) {
    thread_set_thread_name(current_thread(), "bluetooth");
    // Before the wait for Wi-Fi: BlueTool may ask for the controller long before it is there, and then waits for this driver's answer.
    if (bt.stage >= AmethystBtStack) {
        if (!openTransport()) {giveUp(-ENOMEM); return;}
        bt.transport = true;
        thread_t watch = nullptr;
        if (kernel_thread_start(processWatch, nullptr, &watch) == KERN_SUCCESS) thread_deallocate(watch);
    }
    // The survey waits for Wi-Fi as well (its answers include what Wi-Fi leaves), but logs whatever the outcome.
    if (!map(bt.tlmm, 0xf100000, 0x60000)) {giveUp(-ENOMEM); return;}
    const int ready = gate(true);
    native_bluetooth_stats[14] = 1;
    int e = survey();
    native_bluetooth_stats[20] = bt.stage << 4;
    native_bluetooth_stats[21] = bt.source;
    if (!e) e = ready;
    if (e) {giveUp(e); return;}
    if (bt.stage == AmethystBtSurvey) {
        native_bluetooth_stats[0] = 1;
        native_bluetooth_stats[1] = 0;
        printf("[bluetooth] stage=1 survey done\n");
        return;
    }
    const struct qbt_platform ops = {nullptr, allocate, release, nowNs, uartWrite, uartDrained, setRate, uartFlow, uartClock, pump, waitUntil,
                                     stackRx, firmwareGet, firmwarePut, logLine};
    bt.core = qbt_create(&ops);
    if (!bt.core) {giveUp(-ENOMEM); return;}
    if (bt.stage >= AmethystBtFirmware && !bt.source) {giveUp(-EADDRNOTAVAIL); return;}
    e = powerOn();
    if (e || bt.stage < AmethystBtFirmware) {
        const int off = powerOff();
        if (!e) e = off;
    }
    result(true, e);
    if (bt.stage >= AmethystBtFirmware && (!e || bt.transport)) serve();
}
unsigned readStage() {
    unsigned stage = 0;
    if (!PE_parse_boot_argn("bt", &stage, sizeof stage)) {
        if (IORegistryEntry *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane)) {
            OSData *value = OSDynamicCast(OSData, chosen->getProperty("amethyst-bt"));
            if (value && value->getLength() == 4) memcpy(&stage, value->getBytesNoCopy(), 4);
            chosen->release();
        }
    }
    return stage > AmethystBtStack ? 0 : stage;
}
}  // namespace

// patches/xnu/native-bluetooth-runtime-mounts.patch, before launchd starts: does this boot want bluetoothd's side, and then make what it looks for.
extern "C" int amethyst_bluetooth_wants_stack(void) {return readStage() == AmethystBtStack;}
extern "C" int amethyst_bluetooth_prepare(void) {
    uint8_t address[6];
    if (!chooseAddress(address)) return EADDRNOTAVAIL;
    if (!openTransport()) return ENOMEM;
    return publish(address) ? 0 : ENODEV;
}
// AmethystTouchSnapshot.cpp calls this every log round.
extern "C" void amethyst_bluetooth_probe(void) {
    if (bt.started) return;
    bt.started = 1;
    const unsigned stage = readStage();
    if (!stage) return;
    bt.stage = stage;
    native_bluetooth_stats[0] = 1;
    thread_t thread = nullptr;
    if (kernel_thread_start(worker, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
    else giveUp(-ENOMEM);
}
