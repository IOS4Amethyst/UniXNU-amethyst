/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* amethyst (SM7635, volcano) platform of the QcomIris driver (drivers/QcomIris): from marble's package/MarbleVideo.cpp (SM7475, the same
 * VPU 2 generation), with SM7635's numbers and this board's owners. Nothing runs without the switch: /chosen amethyst-video (u32), or
 * avid=N; N is the last step of AmethystVideoStage.h, 1 only reads and logs.
 *
 * Facts (vendor devicetree techpack/video/volcano-vidc.dtsi, volcano.dtsi, volcano-reserved-memory.dtsi:135; mainline milos.dtsi:2268 says
 * the same): registers 0x0aa00000 + 0xf0000, SPI 174, streams 0x1960 and 0x1967 mask 0, dma-coherent, carveout 0x9d400000 + 0x700000, rails
 * CX and MX, firmware vpu20_2v.mbn, PAS 9 (msm_vidc_volcano.c:6163), two pipes.
 * The carveout lies inside the firmware's PIL_Reserved region (amethystPkg MemoryMapLib.c), so XNU never has it as RAM. Guesses are marked GUESS.
 *
 * Owners: the rails, the MM1 bus vote and secure calls go through the WPSS thread's shared interface (package/modem/ModemShared.h, client
 * 3); without it step 2 stops with -11. The apps SMMU is behind the hypervisor: every access is one plain load or store (AsteroidsWifi.cpp). */
#include <IOKit/IOLib.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IORegistryEntry.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <kern/thread.h>
#include <kern/clock.h>
#include <kern/cpu_data.h>
#include <pexpert/pexpert.h>
#include <sys/errno.h>
#include "QcomIrisDevice.h"
extern "C" {
vm_offset_t phystokv(uint64_t pa);
extern uint64_t gPhysBase, gPhysSize;
#include "QcomMdt.h"
#include "QcomScm.h"
#include "AmethystVideoSmmu.h"
#include "../SmmuTableLock.h"
#include "AmethystVideoStage.h"
#include "AmethystVideoCc.h"
#include "AmethystVideoTest.h"
#include "ArmSmmu4KLive.h"
#include "QcomIrisMmu.h"
int armcpu_spi_attach(uint32_t, bool, void (*)(void *), void *, uint32_t *, uint64_t *) __attribute__((weak_import));
int armcpu_spi_mask(uint32_t, bool) __attribute__((weak_import));
int asteroids_modem_file(const char *path, uint8_t **data, size_t *size) __attribute__((weak_import));   /* the add-on in RAM */
/* package/modem/ModemShared.h */
int amethyst_shared_ready(void) __attribute__((weak_import));
int amethyst_shared_rails(uint32_t client, const char *a, uint32_t level_a, const char *b, uint32_t level_b) __attribute__((weak_import));
bool amethyst_chosen_u32(const char *name, uint32_t *value);
int amethyst_shared_mm1(uint32_t client, bool on) __attribute__((weak_import));
int amethyst_shared_scm(uint32_t service, uint32_t command, uint32_t arginfo, uint64_t a, uint64_t b, uint64_t c, uint64_t d, int64_t *x0,
                        uint64_t *x1) __attribute__((weak_import));
int vt_paravirt_attach(void) __attribute__((weak_import));
/* [0] last step passed, [1] step that failed, [2] its error, [3] limit, [4] bank | asid << 8 | output bits << 24, [5] interrupts, [6] thread
 * passes, [7] core state, [8] last system error, [9] recoveries, [10] firmware load result, [11] firmware KiB, [12] clock step that failed |
 * value << 8, [13] secure call x0, [14] its x1, [15] last table status, [16] mapped 4 KiB pages, [17] live buffers, [18] test step |
 * different samples << 8, [19] HFI error, [20] owner state, [21] MHz */
volatile int32_t amethyst_video_stats[24];
/* Step 1's readings: [0] SMMU ID0, [1] ID1, [2] ID2, [3] sCR0, [4] free groups, [5] group of a video stream (-1 none), [6] its SMR, [7] its
 * S2CR, [8] GCC video AHB, [9] XO, [10] AXI0, [11] MVS0C GDSCR (0xffffffff: not read, its bus clock is off), [12] MVS0 GDSCR, [13] PLL0 mode,
 * [14] PLL0 L, [15] MVS0 CBCR */
volatile uint32_t amethyst_video_survey[16];
char amethyst_video_text[128];       /* the firmware's version, or its last error text */
/* [0] packets the firmware sent to a session so far, then the last 24 as a ring: type class (bits 27-24 of the type) << 28 | type's low 12
 * bits << 16 | flags' low byte << 8 | port. Steps 6 and 7 only. */
volatile uint32_t amethyst_video_trace[25];
}

namespace {
constexpr uint64_t kCarveout = 0x9d400000, kCarveoutSize = 0x700000;
constexpr uint32_t kIntid = 32 + QCOM_IRIS_SPI;
// The stock rates (msm_vidc_volcano.c:6052) with their rails (iris_opp_table in milos.dtsi, videocc-volcano.c rate_max). The clock is the
// PLL's, divided by 3. /chosen amethyst-video-mhz picks one; without it the lowest, enough for 1080p60.
constexpr struct Speed {uint32_t mhz, mvs0Hz, cx, mx;} kSpeeds[] = {
    {240, 720000000u, 64, 128}, {338, 1014000000u, 128, 128}, {366, 1098000000u, 192, 128}, {444, 1332000000u, 256, 192}};
const Speed &speed()
{
    static const Speed *chosen;     // the same answer from every caller
    if (!chosen) {
        uint32_t mhz = 0;
        const Speed *found = &kSpeeds[0];
        if (amethyst_chosen_u32("amethyst-video-mhz", &mhz))
            for (const Speed &one : kSpeeds) if (one.mhz == mhz) found = &one;
        chosen = found;
        amethyst_video_stats[21] = static_cast<int32_t>(found->mhz);
    }
    return *chosen;
}
constexpr uint32_t kSharedClient = 3;                // ModemShared.h has 0 WPSS, 1 modem, 2 IPA
constexpr uint32_t kUbwcHbb = 14;                    // GUESS: LPDDR4X (msm_vidc_volcano.c:6346 takes 14 for it, 15 for LPDDR5)
constexpr unsigned kPipes = 2;
constexpr uint16_t kSids[2] = {0x1960, 0x1967}, kSidMasks[2] = {0, 0};
constexpr unsigned kPollBudget = 1000;
constexpr uint32_t kGccPage = 0x32000;              // only the GCC's video registers are mapped

struct Window {IOMemoryMap *map; volatile uint8_t *va; uint64_t size;};
bool mapWindow(Window &w, uint64_t base, uint64_t size, IOOptionBits cache = kIOMapInhibitCache)
{
    IODeviceMemory *memory = IODeviceMemory::withRange(base, size);
    w.map = memory ? memory->map(kIOMapAnywhere | cache) : nullptr;
    if (memory) memory->release();
    w.va = w.map ? reinterpret_cast<volatile uint8_t *>(w.map->getVirtualAddress()) : nullptr;
    w.size = size;
    return w.va != nullptr;
}
void unmap(Window &w) {if (w.map) w.map->release(); w = {};}
void barrier() {__asm__ volatile("dsb sy" ::: "memory");}
// One plain LDR/STR each: the hypervisor emulates the SMMU's registers from the exception syndrome, which only such an access carries. The
// 64-bit ones are what the stock kernel's writeq does there (arm-smmu.h arm_smmu_cb_writeq). GUESS: allowed for a bank the kernel takes.
uint32_t rd(const Window &w, uint64_t at)
{
    uint32_t v;
    __asm__ volatile("ldr %w0, [%1]" : "=r"(v) : "r"(w.va + at) : "memory");
    return v;
}
void wr(const Window &w, uint64_t at, uint32_t value)
{
    __asm__ volatile("str %w0, [%1]" :: "r"(value), "r"(w.va + at) : "memory");
    barrier();
}
uint64_t nowMs() {uint64_t ns; absolutetime_to_nanoseconds(mach_absolute_time(), &ns); return ns / 1000000;}
void cleanToPoc(const volatile void *start, size_t length)
{
    uint64_t ctr;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    const uintptr_t line = static_cast<uintptr_t>(4) << ((ctr >> 16) & 15);
    for (uintptr_t a = reinterpret_cast<uintptr_t>(start) & ~(line - 1); a < reinterpret_cast<uintptr_t>(start) + length; a += line)
        __asm__ volatile("dc civac, %0" :: "r"(a) : "memory");
    barrier();
}
struct TablePages {
    struct Page {uint64_t physical; volatile uint64_t *mapping; IOBufferMemoryDescriptor *memory;};
    Page *pages = nullptr;
    size_t count = 0, capacity = 0;
    uint64_t limit = 0;
    ArmSmmu4KTablePages provider = {};
    size_t lowerBound(uint64_t physical) const
    {
        size_t low = 0, high = count;
        while (low < high) {const size_t mid = low + (high - low) / 2; if (pages[mid].physical < physical) low = mid + 1; else high = mid;}
        return low;
    }
    static int allocate(void *cookie, uint64_t *physical, volatile uint64_t **mapping)
    {
        auto *self = static_cast<TablePages *>(cookie);
        if (self->count == self->capacity) {
            const size_t size = self->capacity ? self->capacity * 2 : 64;
            Page *made = IONewData(Page, size);
            if (!made) return 1;
            if (self->count) memcpy(made, self->pages, sizeof(Page) * self->count);
            if (self->pages) IODeleteData(self->pages, Page, self->capacity);
            self->pages = made; self->capacity = size;
        }
        IOBufferMemoryDescriptor *page = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
            (IOOptionBits)kIODirectionInOut | (IOOptionBits)kIOMemoryPhysicallyContiguous, 4096, (self->limit - 1) & ~UINT64_C(4095));
        if (!page) return 1;
        if (page->prepare() != kIOReturnSuccess) {page->release(); return 1;}
        IOByteCount length = 0;
        const addr64_t at = page->getPhysicalSegment(0, &length, kIOMemoryMapperNone);
        void *virt = page->getBytesNoCopy();
        if (!at || (at & 4095) || at >= self->limit || length < 4096 || !virt) {page->complete(); page->release(); return 1;}
        memset(virt, 0, 4096);
        cleanToPoc(virt, 4096);
        const size_t i = self->lowerBound(at);
        memmove(self->pages + i + 1, self->pages + i, sizeof(Page) * (self->count - i));
        self->pages[i] = {at, static_cast<volatile uint64_t *>(virt), page};
        ++self->count;
        *physical = at; *mapping = static_cast<volatile uint64_t *>(virt);
        return 0;
    }
    static volatile uint64_t *find(void *cookie, uint64_t physical)
    {
        auto *self = static_cast<TablePages *>(cookie);
        const size_t i = self->lowerBound(physical);
        return i < self->count && self->pages[i].physical == physical ? self->pages[i].mapping : nullptr;
    }
    static int overlaps(void *cookie, uint64_t physical, uint64_t bytes)
    {
        auto *self = static_cast<TablePages *>(cookie);
        if (!bytes || !self->count) return 0;
        const size_t i = self->lowerBound(physical > 4095 ? physical - 4095 : 0);
        return i < self->count && self->pages[i].physical < physical + bytes;
    }
};
int publishTable(void *, volatile uint64_t *page, size_t bytes) {cleanToPoc(page, bytes); return 0;}

struct Video {
    Window vpu, gcc, videocc, smmu;
    IOLock *lock;
    struct qcom_iris_core core;
    struct qcom_iris_vpu_io vpuIo;
    struct amethyst_video_cc_io ccIo;
    struct amethyst_video_cc_state cc;
    struct amethyst_video_smmu_domain domain;
    struct qcom_iris_mmu mmu;
    TablePages tables;
    QcomIrisBuffer uc;
    uint8_t *firmware;
    size_t firmwareSize;
    bool voted, ready, initSignalled, attached, threads;
    IOSimpleLock *irqLock;
    unsigned irqDepth;
    volatile uint32_t irqPending;
    uint64_t suspendAt, recoveryAt;
    uint32_t workPending;
    struct amethyst_video_test test;
};
Video *vp;
#define v (*vp)

uint32_t vpuRead(void *, uint32_t offset) {return rd(v.vpu, offset);}
void vpuWrite(void *, uint32_t offset, uint32_t value) {wr(v.vpu, offset, value);}
void delayUs(void *, unsigned us) {IODelay(us);}
uint32_t ccRead(void *, enum amethyst_video_cc_window w, uint32_t offset) {return w == AmethystVideoGcc ? rd(v.gcc, offset - kGccPage) : rd(v.videocc, offset);}
void ccWrite(void *, enum amethyst_video_cc_window w, uint32_t offset, uint32_t value) {w == AmethystVideoGcc ? wr(v.gcc, offset - kGccPage, value) : wr(v.videocc, offset, value);}
uint32_t smmuRead(void *, uint32_t offset) {return rd(v.smmu, offset);}
void smmuWrite(void *, uint32_t offset, uint32_t value) {wr(v.smmu, offset, value);}
int kitRead32(void *, size_t at, uint32_t *value) {if (at + 4 > v.smmu.size) return 1; *value = rd(v.smmu, at); return 0;}
int kitRead64(void *, size_t at, uint64_t *value)
{
    if (at + 8 > v.smmu.size || (at & 7)) return 1;
    __asm__ volatile("ldr %0, [%1]" : "=r"(*value) : "r"(v.smmu.va + at) : "memory");
    return 0;
}
int kitWrite32(void *, size_t at, uint32_t value) {if (at + 4 > v.smmu.size) return 1; wr(v.smmu, at, value); return 0;}
int kitWrite64(void *, size_t at, uint64_t value)
{
    if (at + 8 > v.smmu.size || (at & 7)) return 1;
    __asm__ volatile("str %0, [%1]" :: "r"(value), "r"(v.smmu.va + at) : "memory");
    barrier();
    return 0;
}
int kitBarrier(void *) {barrier(); return 0;}


// ---- the shared owner: rails, the bus vote, secure calls ----
bool scm(uint32_t service, uint32_t command, uint32_t arginfo, uint64_t a, uint64_t b = 0, uint64_t c = 0, uint64_t d = 0)
{
    int64_t x0 = -1;
    uint64_t x1 = 0;
    if (!amethyst_shared_scm) return false;
    const int rc = amethyst_shared_scm(service, command, arginfo, a, b, c, d, &x0, &x1);
    if (rc) {amethyst_video_stats[13] = (int32_t)x0; amethyst_video_stats[14] = (int32_t)x1;}
    return !rc;
}
constexpr uint32_t kSvcBoot = 0x01, kBootSetRemoteState = 0x0a, kSvcMp = 0x0c, kMpVideoVar = 0x08;   // qcom_scm.h

int vote(bool on)
{
    if (v.voted == on) return 0;
    if (!amethyst_shared_ready || !amethyst_shared_rails || !amethyst_shared_mm1) return -11;
    int rc = 0;
    if (on) {
        v.voted = true;   // from here a drop is owed
        rc = amethyst_shared_rails(kSharedClient, "mx.lvl", speed().mx, "cx.lvl", speed().cx);
        if (!rc) rc = amethyst_shared_mm1(kSharedClient, true);
        if (!rc) return 0;
    }
    (void)amethyst_shared_mm1(kSharedClient, false);
    (void)amethyst_shared_rails(kSharedClient, "cx.lvl", 0, "mx.lvl", 0);
    v.voted = false;
    return rc;
}
int clockFailure() {amethyst_video_stats[12] = (int32_t)(v.cc.failed_step | v.cc.failed_value << 8); return -EIO;}
int powerOnController(void *)
{
    if (const int rc = vote(true)) return rc;
    if (amethyst_video_cc_configure(&v.ccIo, &v.cc, speed().mvs0Hz) && amethyst_video_cc_controller_on(&v.ccIo, &v.cc)) return 0;
    (void)clockFailure();
    (void)vote(false);
    return -EIO;
}
int powerOnHardware(void *) {return amethyst_video_cc_hardware_on(&v.ccIo, &v.cc) ? 0 : clockFailure();}
int setHwmode(void *) {return amethyst_video_cc_hardware_mode(&v.ccIo, &v.cc, true) ? 0 : -EIO;}
void powerOffHardware(void *) {amethyst_video_cc_hardware_off(&v.ccIo, &v.cc);}
// The clocks' owner turns them off before the rails' votes go. This may run on the interrupt or work thread with the lock held.
void powerOffController(void *) {amethyst_video_cc_controller_off(&v.ccIo, &v.cc); (void)vote(false);}

// ---- the firmware: vpu20_2v.mbn, one file in the add-on already in RAM ----
int fileRead(void *, uint64_t offset, void *to, size_t length)
{
    if (offset > v.firmwareSize || length > v.firmwareSize - offset) return EIO;
    memcpy(to, v.firmware + offset, length);
    return 0;
}
int openFirmware()
{
    if (v.firmware) return 0;
    if (!asteroids_modem_file) return -ENOTSUP;
    const int rc = asteroids_modem_file("vpu20_2v.mbn", &v.firmware, &v.firmwareSize);
    if (rc) {v.firmware = nullptr; return -rc;}
    amethyst_video_stats[11] = (int32_t)(v.firmwareSize >> 10);
    return 0;
}
// Aligned stores only: the carveout is mapped write-combined, where memcpy and bzero fault (AmethystWpssRemote.cpp regionWrite).
void regionWrite(volatile uint8_t *to, const uint8_t *from, size_t n)
{
    size_t i = 0;
    for (; i < n && (reinterpret_cast<uintptr_t>(to + i) & 7); ++i) to[i] = from ? from[i] : 0;
    for (; n - i >= 8; i += 8) {
        uint64_t word = 0;
        if (from) memcpy(&word, from + i, 8);
        *reinterpret_cast<volatile uint64_t *>(to + i) = word;
    }
    for (; i < n; ++i) to[i] = from ? from[i] : 0;
}
bool shutdownFirmware() {return scm(QCOM_SCM_SVC_PIL, QCOM_SCM_PAS_SHUTDOWN, qcom_scm_args(1, 0, 0, 0), QCOM_IRIS_PAS_ID);}
int loadFirmwareImage()
{
    int rc = openFirmware();
    if (rc) return rc;
    QcomMdtImage *image = IOMallocType(QcomMdtImage);
    IOBufferMemoryDescriptor *meta = nullptr;
    Window region = {};
    bool initialized = false;
    if (qcom_mdt_parse(image, v.firmwareSize, fileRead, nullptr) || qcom_mdt_span(image) > kCarveoutSize) rc = -EINVAL;
    const uint64_t bytes = rc ? 0 : qcom_mdt_metadata_size(image);
    if (!rc) {
        meta = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task, (IOOptionBits)kIODirectionInOut |
            (IOOptionBits)kIOMemoryPhysicallyContiguous, bytes, 0xfffffffffffff000ull);
        if (meta && meta->prepare() != kIOReturnSuccess) {meta->release(); meta = nullptr;}
        if (!meta) rc = -ENOMEM;
    }
    if (!rc) {
        uint8_t *va = static_cast<uint8_t *>(meta->getBytesNoCopy());
        if (qcom_mdt_metadata(image, fileRead, nullptr, va, bytes)) rc = -EINVAL;
        else cleanToPoc(va, bytes);
    }
    if (!rc) {
        initialized = true;
        if (!scm(QCOM_SCM_SVC_PIL, QCOM_SCM_PAS_INIT_IMAGE, qcom_scm_args(2, QCOM_SCM_VAL, QCOM_SCM_RW, 0), QCOM_IRIS_PAS_ID,
                 meta->getPhysicalSegment(0, nullptr, kIOMemoryMapperNone)))
            rc = -EACCES;   // the secure world refuses this image
    }
    if (!rc && image->relocatable &&
        !scm(QCOM_SCM_SVC_PIL, QCOM_SCM_PAS_MEM_SETUP, qcom_scm_args(3, 0, 0, 0), QCOM_IRIS_PAS_ID, kCarveout, qcom_mdt_span(image)))
        rc = -EFAULT;
    if (!rc && !mapWindow(region, kCarveout, kCarveoutSize, kIOMapWriteCombineCache)) rc = -ENOMEM;
    for (unsigned i = 0; !rc && i < image->count; ++i) {
        const QcomMdtSegment &s = image->segment[i];
        uint64_t at = 0;
        if (!s.load) continue;
        if (qcom_mdt_place(image, i, kCarveout, kCarveoutSize, &at) || s.file_offset > v.firmwareSize ||
            s.file_size > v.firmwareSize - s.file_offset) {rc = -EINVAL; break;}
        regionWrite(region.va + at, v.firmware + s.file_offset, (size_t)s.file_size);
        if (s.memory_size > s.file_size) regionWrite(region.va + at + s.file_size, nullptr, (size_t)(s.memory_size - s.file_size));
    }
    barrier();
    unmap(region);   // nothing of ours touches the carveout once the secure world has it
    if (!rc && !scm(QCOM_SCM_SVC_PIL, QCOM_SCM_PAS_AUTH_AND_RESET, qcom_scm_args(1, 0, 0, 0), QCOM_IRIS_PAS_ID)) rc = -EPERM;
    // Content protection ranges: iris_platform_vpu2.c milos_data tz_cp_config (non_secure_cb 0x25800000, secure_non_pixel_cb).
    if (!rc && !scm(kSvcMp, kMpVideoVar, qcom_scm_args(4, 0, 0, 0), 0, 0x25800000, 0x01000000, 0x24800000)) rc = -EIO;
    if (rc && initialized) (void)shutdownFirmware();
    if (meta) {meta->complete(); meta->release();}
    IOFreeType(image, QcomMdtImage);
    return rc;
}
int loadFirmware(void *) {return amethyst_video_stats[10] = loadFirmwareImage();}
void unloadFirmware(void *) {(void)shutdownFirmware();}
int setRemoteState(void *, bool resume) {return scm(kSvcBoot, kBootSetRemoteState, qcom_scm_args(2, 0, 0, 0), resume ? 1 : 0, 0) ? 0 : -EIO;}

void irqDepth(int change)
{
    const IOInterruptState state = IOSimpleLockLockDisableInterrupt(v.irqLock);
    const unsigned before = v.irqDepth;
    v.irqDepth = change > 0 ? before + 1 : before ? before - 1 : 0;
    if (!before && v.irqDepth) armcpu_spi_mask(kIntid, true);
    else if (before && !v.irqDepth) armcpu_spi_mask(kIntid, false);
    IOSimpleLockUnlockEnableInterrupt(v.irqLock, state);
}
void enableIrq(void *) {irqDepth(-1);}
void disableIrq(void *) {irqDepth(1);}
void primary(void *)
{
    irqDepth(1);
    amethyst_video_stats[5] = amethyst_video_stats[5] + 1;
    __atomic_store_n(&v.irqPending, 1u, __ATOMIC_RELEASE);
    thread_wakeup((event_t)&v.irqPending);
}
bool waitInit(void *, unsigned ms)
{
    uint64_t deadline;
    clock_interval_to_deadline(ms, kMillisecondScale, &deadline);
    while (!v.initSignalled && mach_absolute_time() < deadline) IOLockSleepDeadline(v.lock, &v.initSignalled, deadline, THREAD_UNINT);
    const bool signalled = v.initSignalled;
    v.initSignalled = false;
    return signalled;
}
void signalInit(void *) {v.initSignalled = true; IOLockWakeup(v.lock, &v.initSignalled, false);}
void scheduleWork(uint64_t *slot, unsigned ms)
{
    *slot = nowMs() + ms;
    if (!*slot) *slot = 1;
    __atomic_store_n(&v.workPending, 1u, __ATOMIC_RELEASE);
    thread_wakeup((event_t)&v.workPending);
}
void scheduleRecovery(void *, unsigned ms) {scheduleWork(&v.recoveryAt, ms);}
void scheduleSuspend(void *, unsigned ms) {scheduleWork(&v.suspendAt, ms);}
uint64_t nowOp(void *) {return nowMs();}
void logText(void *, const char *text)
{
    const bool version = strnstr(text, "video-firmware", 32) || !strncmp(text, "vfw", 3);
    if (version || strnstr(text, "VFW_E", 24) || strnstr(text, "VFW_F", 24) || !strncmp(text, "iris:", 5)) {
        strlcpy(amethyst_video_text, text, sizeof amethyst_video_text);
        IOLog("amethyst-video: %s\n", amethyst_video_text);
    }
}
void traceMessage(void *, const void *message)
{
    if (__atomic_load_n(&v.ready, __ATOMIC_ACQUIRE) || v.test.picture) return;   // not the flush after the picture, or after giving up
    for (const struct qcom_iris_hfi_packet *p = qcom_iris_hfi_next(message, nullptr); p; p = qcom_iris_hfi_next(message, p)) {
        const uint32_t n = amethyst_video_trace[0];
        amethyst_video_trace[1 + n % 24] = ((p->type >> 24) & 15) << 28 | (p->type & 0xfff) << 16 | (p->flags & 255) << 8 | (p->port & 255);
        amethyst_video_trace[0] = n + 1;
    }
}
const struct qcom_iris_core_ops kOps = {nullptr, powerOnController, powerOnHardware, setHwmode, powerOffHardware, powerOffController,
    loadFirmware, unloadFirmware, setRemoteState, enableIrq, disableIrq, waitInit, signalInit, scheduleRecovery, scheduleSuspend, nowOp,
    logText, traceMessage};

void note()
{
    amethyst_video_stats[7] = (int32_t)v.core.state;
    amethyst_video_stats[8] = (int32_t)v.core.last_error;
    amethyst_video_stats[9] = (int32_t)v.core.recoveries;
    amethyst_video_stats[15] = (int32_t)v.mmu.last_status;
    amethyst_video_stats[16] = (int32_t)(v.mmu.iova.allocated / 4096);
}

void irqThread(void *, wait_result_t)
{
    thread_set_thread_name(current_thread(), "amethyst-video-irq");
    for (;;) {
        assert_wait((event_t)&v.irqPending, THREAD_UNINT);
        if (__atomic_exchange_n(&v.irqPending, 0u, __ATOMIC_ACQ_REL)) clear_wait(current_thread(), THREAD_AWAKENED);
        else {thread_block(THREAD_CONTINUE_NULL); __atomic_store_n(&v.irqPending, 0u, __ATOMIC_RELEASE);}
        IOLockLock(v.lock);
        const bool enable = qcom_iris_core_thread(&v.core);
        amethyst_video_stats[6] = amethyst_video_stats[6] + 1;
        note();
        IOLockUnlock(v.lock);
        if (enable) irqDepth(-1);
    }
}

void workThread(void *, wait_result_t)
{
    thread_set_thread_name(current_thread(), "amethyst-video-work");
    for (;;) {
        IOLockLock(v.lock);
        const uint64_t now = nowMs();
        if (v.recoveryAt && now >= v.recoveryAt) {
            v.recoveryAt = 0;
            qcom_iris_core_recover(&v.core);
        }
        if (v.suspendAt && nowMs() >= v.suspendAt) {
            v.suspendAt = 0;
            qcom_iris_core_autosuspend(&v.core);
        }
        note();
        uint64_t next = UINT64_MAX;
        if (v.recoveryAt && v.recoveryAt < next) next = v.recoveryAt;
        if (v.suspendAt && v.suspendAt < next) next = v.suspendAt;
        IOLockUnlock(v.lock);
        if (next == UINT64_MAX) assert_wait((event_t)&v.workPending, THREAD_UNINT);
        else {
            const uint64_t t = nowMs();
            uint64_t deadline;
            clock_interval_to_deadline(next > t ? (uint32_t)(next - t) : 0, kMillisecondScale, &deadline);
            assert_wait_deadline((event_t)&v.workPending, THREAD_UNINT, deadline);
        }
        if (__atomic_exchange_n(&v.workPending, 0u, __ATOMIC_ACQ_REL)) clear_wait(current_thread(), THREAD_AWAKENED);
        else {thread_block(THREAD_CONTINUE_NULL); __atomic_store_n(&v.workPending, 0u, __ATOMIC_RELEASE);}
    }
}

void *hostAllocate(void *, size_t bytes) {return IOMallocData(bytes);}
void hostRelease(void *, void *memory, size_t bytes) {IOFreeData(memory, bytes);}

int mapPrepared(IOMemoryDescriptor *memory, uint64_t first, uint64_t end, uint32_t align, uint32_t *iova)
{
    size_t count = 0;
    for (uint64_t at = first; at < end;) {
        IOByteCount length = 0;
        const addr64_t pa = memory->getPhysicalSegment(at, &length, kIOMemoryMapperNone);
        if (!pa || (pa & 4095) || !length) return -EFAULT;
        if (pa + length > (UINT64_C(1) << v.mmu.arena.config.output_bits)) return -EFAULT;
        at += length > end - at ? end - at : length;
        ++count;
    }
    struct qcom_iris_segment *segments = IONewData(struct qcom_iris_segment, count);
    if (!segments) return -ENOMEM;
    size_t n = 0;
    for (uint64_t at = first; at < end; ++n) {
        IOByteCount length = 0;
        const addr64_t pa = memory->getPhysicalSegment(at, &length, kIOMemoryMapperNone);
        const uint64_t take = length > end - at ? end - at : length;
        segments[n] = {pa, (take + 4095) & ~UINT64_C(4095)};
        at += take;
    }
    const int rc = qcom_iris_mmu_map(&v.mmu, segments, count, align, iova);
    IODeleteData(segments, struct qcom_iris_segment, count);
    return rc;
}
}  // namespace

// Ready for clients only once every step has passed; the test uses the core directly.
bool QcomIrisDeviceReady(void) {return vp && __atomic_load_n(&v.ready, __ATOMIC_ACQUIRE);}
IOLock *QcomIrisDeviceLock(void) {return vp ? v.lock : nullptr;}
struct qcom_iris_core *QcomIrisDeviceCore(void) {return QcomIrisDeviceReady() ? &v.core : nullptr;}

void QcomIrisDeviceCacheFlush(IOMemoryDescriptor *memory, uint64_t length)
{
    if (!memory || !length) return;
    const uint64_t maxLen = memory->getLength();
    if (length > maxLen) length = maxLen;
    const uint64_t total = (length + 4095) & ~UINT64_C(4095);
    uint64_t at = 0;
    while (at < total && at < maxLen) {
        IOByteCount segLen = 0;
        const addr64_t paBase = memory->getPhysicalSegment(at, &segLen, kIOMemoryMapperNone);
        if (!paBase || !segLen) break;
        const uint64_t rem = maxLen - at;
        const uint64_t want = total - at;
        uint64_t take = segLen;
        if (take > rem) take = rem;
        if (take > want) take = want;
        const uint64_t firstPage = paBase & ~UINT64_C(4095);
        const uint64_t endPage = (paBase + take + 4095) & ~UINT64_C(4095);
        for (uint64_t page = firstPage; page < endPage;) {
            disable_preemption();
            uint64_t ctr;
            __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
            const uintptr_t line = static_cast<uintptr_t>(4) << ((ctr >> 16) & 15);
            __asm__ volatile("dsb sy" ::: "memory");
            for (unsigned run = 0; run < 64 && page < endPage; ++run, page += 4096) {
                if (page < gPhysBase || page - gPhysBase >= gPhysSize) continue;
                const vm_offset_t alias = phystokv(page);
                if (!alias) continue;
                for (uintptr_t a = alias, e = alias + 4096; a < e; a += line)
                    __asm__ volatile("dc civac, %0" :: "r"(a) : "memory");
            }
            __asm__ volatile("dsb sy" ::: "memory");
            enable_preemption();
        }
        at += take;
    }
}

int QcomIrisDeviceAllocate(uint64_t bytes, QcomIrisBuffer *b)
{
    *b = {};
    bytes = (bytes + 4095) & ~UINT64_C(4095);
    const uint64_t limit = UINT64_C(1) << v.mmu.arena.config.output_bits;
    IOBufferMemoryDescriptor *memory = limit >= (UINT64_C(1) << 36)
        ? IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, (IOOptionBits)kIODirectionInOut | (IOOptionBits)kIOMemoryPageable, bytes, 4096)
        : IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task, (IOOptionBits)kIODirectionInOut, bytes, (limit - 1) & ~UINT64_C(4095));
    if (!memory) {return -ENOMEM;}
    if (const IOReturn wired = memory->prepare(); wired != kIOReturnSuccess) {memory->release(); return -ENOMEM;}
    bzero(memory->getBytesNoCopy(), (size_t)bytes);
    QcomIrisDeviceCacheFlush(memory, bytes);
    uint32_t iova = 0;
    const int rc = mapPrepared(memory, 0, bytes, 4096, &iova);
    if (rc) {memory->complete(); memory->release(); return rc;}
    *b = {memory, iova, 0, bytes, memory->getBytesNoCopy(), nullptr};
    amethyst_video_stats[17] = amethyst_video_stats[17] + 1;
    return 0;
}

int QcomIrisDeviceMap(IOMemoryDescriptor *memory, uint64_t offset, uint64_t length, QcomIrisBuffer *b)
{
    *b = {};
    if (!memory || !length || offset + length > memory->getLength() || offset + length < offset) return -EINVAL;
    const uint64_t first = offset & ~UINT64_C(4095), end = (offset + length + 4095) & ~UINT64_C(4095);
    if (memory->prepare(kIODirectionInOut) != kIOReturnSuccess) return -ENOMEM;
    memory->retain();
    uint32_t iova = 0;
    const int rc = mapPrepared(memory, first, end > memory->getLength() ? memory->getLength() : end, 4096, &iova);
    if (rc) {memory->complete(kIODirectionInOut); memory->release(); return rc;}
    *b = {memory, iova, first, end - first, nullptr, nullptr};
    amethyst_video_stats[17] = amethyst_video_stats[17] + 1;
    return 0;
}

void QcomIrisDeviceRelease(QcomIrisBuffer *b)
{
    if (!b->memory) return;
    if (qcom_iris_mmu_unmap(&v.mmu, b->iova, (b->bytes + 4095) & ~UINT64_C(4095))) {*b = {}; return;}
    b->memory->complete(kIODirectionInOut);
    b->memory->release();
    amethyst_video_stats[17] = amethyst_video_stats[17] - 1;
    *b = {};
}

int QcomIrisDeviceSend(const void *message, uint32_t size) {return qcom_iris_core_send(&v.core, message, size);}
bool QcomIrisDeviceWait(struct qcom_iris_session *s, unsigned ms)
{
    uint64_t deadline;
    clock_interval_to_deadline(ms, kMillisecondScale, &deadline);
    while (!s->responded && s->state != QcomIrisError && mach_absolute_time() < deadline)
        IOLockSleepDeadline(v.lock, s, deadline, THREAD_UNINT);
    return s->responded;
}
void QcomIrisDeviceSignal(struct qcom_iris_session *s) {IOLockWakeup(v.lock, s, false);}
int QcomIrisDeviceAllocateInternal(uint32_t bytes, uint64_t *device_addr, void **handle)
{
    QcomIrisBuffer *b = IOMallocType(QcomIrisBuffer);
    const int rc = QcomIrisDeviceAllocate(bytes, b);
    if (rc) {IOFreeType(b, QcomIrisBuffer); return rc;}
    *device_addr = b->iova;
    *handle = b;
    return 0;
}
void QcomIrisDeviceReleaseInternal(void *handle)
{
    auto *b = static_cast<QcomIrisBuffer *>(handle);
    if (!b) return;
    QcomIrisDeviceRelease(b);
    IOFreeType(b, QcomIrisBuffer);
}


namespace {
// ---- the steps (AmethystVideoStage.h) ----
// Step 1. Reads the SMMU's group table (as the Wi-Fi code does), the GCC's video branches, the video clock controller only when its bus
// clock already runs (a read without it would hang the bus), and the firmware file's headers from RAM. Writes nothing.
int survey()
{
    const uint32_t id0 = rd(v.smmu, 0x20), id1 = rd(v.smmu, 0x24), id2 = rd(v.smmu, 0x28);
    uint32_t free = 0, slots = id0 & 255;
    amethyst_video_survey[0] = id0; amethyst_video_survey[1] = id1; amethyst_video_survey[2] = id2;
    amethyst_video_survey[3] = rd(v.smmu, 0);
    amethyst_video_survey[5] = ~0u;
    for (uint32_t i = 0; i < (slots > 128 ? 128 : slots); ++i) {
        const uint32_t smr = rd(v.smmu, 0x800 + 4 * i);
        if (!(smr >> 31)) {++free; continue;}
        for (const uint16_t sid : kSids) {
            if (((smr ^ sid) & 0x7fff & ~(smr >> 16)) != 0) continue;
            amethyst_video_survey[5] = i; amethyst_video_survey[6] = smr; amethyst_video_survey[7] = rd(v.smmu, 0xc00 + 4 * i);
        }
    }
    amethyst_video_survey[4] = free;
    amethyst_video_survey[8] = rd(v.gcc, 0x004); amethyst_video_survey[9] = rd(v.gcc, 0x024); amethyst_video_survey[10] = rd(v.gcc, 0x018);
    const bool bus = !(amethyst_video_survey[8] >> 31) && (amethyst_video_survey[8] & 1);
    const uint32_t cc[5] = {0x804c, 0x80a4, 0x0000, 0x0010, 0x80b8};
    for (unsigned i = 0; i < 5; ++i) amethyst_video_survey[11 + i] = bus ? rd(v.videocc, cc[i]) : ~0u;
    // The file is looked for and parsed, not sent anywhere; its absence is a finding, not a failure of the survey.
    int rc = openFirmware();
    if (!rc) {
        QcomMdtImage *image = IOMallocType(QcomMdtImage);
        if (qcom_mdt_parse(image, v.firmwareSize, fileRead, nullptr) || qcom_mdt_span(image) > kCarveoutSize) rc = -EINVAL;
        IOFreeType(image, QcomMdtImage);
    }
    amethyst_video_stats[10] = rc;
    amethyst_video_stats[20] = amethyst_shared_ready ? amethyst_shared_ready() : -2;
    return 0;
}
// Step 2 and 4: the controller and the hardware on, then with firmware the image started and shut down, then everything off.
int powerRound(bool firmware)
{
    int rc = powerOnController(nullptr);
    if (rc) return rc;
    rc = powerOnHardware(nullptr);
    if (!rc) {
        qcom_iris_vpu_preset(&v.vpuIo);
        if (firmware) {
            rc = loadFirmware(nullptr);
            if (!rc && !shutdownFirmware()) rc = -EIO;
        }
        powerOffHardware(nullptr);
    }
    qcom_iris_vpu_power_off_controller(&v.vpuIo);
    powerOffController(nullptr);
    return rc;
}
void giveBack(IOBufferMemoryDescriptor *memory) {memory->complete(); memory->release();}
void domainDown()
{
    const struct amethyst_video_smmu_io io = {nullptr, smmuRead, smmuWrite};
    if (v.uc.memory) QcomIrisDeviceRelease(&v.uc);
    if (v.domain.routed) amethyst_video_smmu_unroute(&io, &v.domain);
    if (v.mmu.programmed && qcom_iris_mmu_disable(&v.mmu)) return;   // still walking: its tables stay
    qcom_iris_mmu_free(&v.mmu);
    for (size_t i = 0; i < v.tables.count; ++i) giveBack(v.tables.pages[i].memory);
    if (v.tables.pages) IODeleteData(v.tables.pages, TablePages::Page, v.tables.capacity);
    v.tables.pages = nullptr; v.tables.count = v.tables.capacity = 0;
}
// Step 3. The streams are routed only while the VPU is off or after its bank translates.
int domainUp()
{
    const struct amethyst_video_smmu_io io = {nullptr, smmuRead, smmuWrite};
    SmmuTableLock lock;   // to the route below
    int rc = amethyst_video_smmu_pick(&io, kSids, kSidMasks, 2, &v.domain);
    if (rc == -EBUSY) {
        amethyst_video_survey[5] = v.domain.busy_slot; amethyst_video_survey[6] = v.domain.busy_smr; amethyst_video_survey[7] = v.domain.busy_s2cr;
    }
    if (rc) return rc;
    static const uint8_t oas[6] = {32, 36, 40, 42, 44, 48};
    const unsigned code = (v.domain.id2 >> 4) & 15, output = code < 6 ? oas[code] : 0;
    if (!output) return -ENOTSUP;
    v.tables.limit = UINT64_C(1) << output;
    v.tables.provider = {&v.tables, TablePages::allocate, TablePages::find, TablePages::overlaps};
    const struct qcom_iris_mmu_memory memory = {nullptr, hostAllocate, hostRelease};
    const ArmSmmu4KLiveVisibility visibility = {nullptr, publishTable};
    rc = qcom_iris_mmu_prepare(&v.mmu, &memory, &v.tables.provider, &visibility, output);
    const ArmSmmu4KIo kit = {nullptr, (size_t)AMETHYST_VIDEO_SMMU_SIZE, kitRead32, kitRead64, kitWrite32, kitWrite64, kitBarrier};
    if (!rc) rc = qcom_iris_mmu_program(&v.mmu, &kit, v.domain.bank, v.domain.asid, kPollBudget);
    if (!rc) rc = amethyst_video_smmu_route(&io, &v.domain);
    lock.release();
    amethyst_video_stats[4] = (int32_t)(v.domain.bank | v.domain.asid << 8 | output << 24);
    const uint32_t region = qcom_iris_uc_region_size();
    if (!rc) {
        // The queues: uncached for the CPU, so they are right whether or not the VPU's accesses snoop (the devicetree says dma-coherent).
        IOBufferMemoryDescriptor *queues = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task, (IOOptionBits)kIODirectionInOut |
            (IOOptionBits)kIOMapInhibitCache, region, ((UINT64_C(1) << output) - 1) & ~UINT64_C(4095));
        if (queues && queues->prepare() != kIOReturnSuccess) {queues->release(); queues = nullptr;}
        if (!queues) rc = -ENOMEM;
        uint32_t iova = 0;
        if (!rc) {
            volatile uint64_t *words = static_cast<volatile uint64_t *>(queues->getBytesNoCopy());
            for (size_t i = 0; i < region / 8; ++i) words[i] = 0;
            barrier();
            rc = mapPrepared(queues, 0, region, 1u << 20, &iova);
            if (rc) giveBack(queues);
        }
        if (!rc) {
            v.uc = {queues, iova, 0, region, queues->getBytesNoCopy(), nullptr};
            amethyst_video_stats[17] = amethyst_video_stats[17] + 1;
        }
    }
    amethyst_video_stats[15] = (int32_t)v.mmu.last_status;
    if (rc) {domainDown(); return rc;}
    uint8_t *base = static_cast<uint8_t *>(v.uc.cpu);
    const struct qcom_iris_queues queues = {base, v.uc.iova};
    qcom_iris_core_setup(&v.core, &kOps, &v.vpuIo, &queues, reinterpret_cast<volatile uint32_t *>(base + QCOM_IRIS_QUEUE_BYTES),
                         v.uc.iova + (uint32_t)QCOM_IRIS_QUEUE_BYTES, kPipes);
    v.core.vpu2 = true;
    v.core.ubwc_hbb = kUbwcHbb;
    return 0;
}
int attach()
{
    if (!v.attached) {
        v.irqDepth = 1;
        if (!armcpu_spi_attach || !armcpu_spi_mask || armcpu_spi_attach(kIntid, false, primary, nullptr, nullptr, nullptr)) return -ENXIO;
        armcpu_spi_mask(kIntid, true);
        v.attached = true;
    }
    if (!v.threads) {
        thread_t thread = nullptr;
        if (kernel_thread_start(irqThread, nullptr, &thread) != KERN_SUCCESS) return -ENOMEM;
        thread_deallocate(thread);
        v.threads = true;   // one is enough to count: a second try would start the first again
        if (kernel_thread_start(workThread, nullptr, &thread) != KERN_SUCCESS) return -ENOMEM;
        thread_deallocate(thread);
    }
    return 0;
}
void coreDown()
{
    IOLockLock(v.lock);
    v.recoveryAt = v.suspendAt = 0;
    qcom_iris_core_deinit(&v.core);
    v.recoveryAt = v.suspendAt = 0;
    note();
    IOLockUnlock(v.lock);
}
int coreUp()
{
    if (const int rc = attach()) return rc;
    IOLockLock(v.lock);
    v.initSignalled = false;
    int rc = qcom_iris_core_get(&v.core);
    if (!rc) {rc = qcom_iris_core_init(&v.core); qcom_iris_core_put(&v.core);}
    note();
    IOLockUnlock(v.lock);
    if (rc) coreDown();
    return rc;
}

int testSend(void *, const void *message, uint32_t size) {return QcomIrisDeviceSend(message, size);}
int testAllocate(void *, uint32_t bytes, uint64_t *address, void **handle) {return QcomIrisDeviceAllocateInternal(bytes, address, handle);}
void testRelease(void *, void *handle) {QcomIrisDeviceReleaseInternal(handle);}
bool testWait(void *, struct qcom_iris_session *s, unsigned ms) {return QcomIrisDeviceWait(s, ms) || s->responded;}
void testSignal(void *, struct qcom_iris_session *s) {QcomIrisDeviceSignal(s);}
int testBuffer(void *, uint32_t bytes, struct amethyst_video_test_buffer *b)
{
    void *handle = nullptr;
    uint64_t device = 0;
    if (const int rc = QcomIrisDeviceAllocateInternal(bytes, &device, &handle)) return rc;
    *b = {device, static_cast<uint8_t *>(static_cast<QcomIrisBuffer *>(handle)->cpu), bytes, handle};
    return 0;
}
void testFree(void *, struct amethyst_video_test_buffer *b) {QcomIrisDeviceReleaseInternal(b->handle); *b = {};}
void testSync(void *, struct amethyst_video_test_buffer *b) {QcomIrisDeviceCacheFlush(static_cast<QcomIrisBuffer *>(b->handle)->memory, b->bytes);}
bool testSleep(void *, volatile uint32_t *flag, unsigned ms)
{
    uint64_t deadline;
    clock_interval_to_deadline(ms, kMillisecondScale, &deadline);
    while (!*flag && mach_absolute_time() < deadline) IOLockSleepDeadline(v.lock, const_cast<uint32_t *>(flag), deadline, THREAD_UNINT);
    return *flag != 0;
}
void testWake(void *, volatile uint32_t *flag) {IOLockWakeup(v.lock, const_cast<uint32_t *>(flag), false);}
int session(bool picture)
{
    const struct amethyst_video_test_ops ops = {
        {nullptr, testSend, testAllocate, testRelease, testWait, testSignal, nullptr, nullptr, nullptr, nullptr},
        testBuffer, testFree, testSync, testSleep, testWake};
    IOLockLock(v.lock);
    int rc = qcom_iris_core_get(&v.core);
    if (!rc) {
        amethyst_video_test_setup(&v.test, &ops, &v.core.header_id, &v.core.packet_id, qcom_iris_core_session_id(&v.core), kPipes, true);
        rc = qcom_iris_core_add_session(&v.core, &v.test.session);
        if (!rc) {
            const unsigned step = amethyst_video_test_run(&v.test, picture);
            qcom_iris_core_remove_session(&v.core, &v.test.session);
            amethyst_video_stats[18] = (int32_t)(step | v.test.different << 8);
            amethyst_video_stats[19] = (int32_t)v.test.error;
            if (step) rc = -EIO;
        }
        qcom_iris_core_put(&v.core);
    }
    note();
    IOLockUnlock(v.lock);
    return rc;
}
int publish()
{
    if (!vt_paravirt_attach) return -ENOTSUP;
    __atomic_store_n(&v.ready, true, __ATOMIC_RELEASE);
    if (!vt_paravirt_attach()) return 0;
    __atomic_store_n(&v.ready, false, __ATOMIC_RELEASE);
    return -EIO;
}

int runStep(void *, unsigned stage)
{
    int rc = -EINVAL;
    switch (stage) {
    case AmethystVideoSurvey: rc = survey(); break;
    case AmethystVideoPower:
        // The owner's thread is up some seconds into the boot, or never (Wi-Fi off, or a build without the shared interface).
        rc = amethyst_shared_ready ? -ETIMEDOUT : -11;
        for (unsigned i = 0; amethyst_shared_ready && i < 240; ++i) {
            const int ready = amethyst_shared_ready();
            amethyst_video_stats[20] = ready;
            if (ready > 0) {rc = 0; break;}
            if (ready < 0) {rc = -11; break;}
            IOSleep(250);
        }
        if (!rc) rc = powerRound(false);
        break;
    case AmethystVideoDomain: rc = domainUp(); break;
    case AmethystVideoFirmware: rc = powerRound(true); break;
    case AmethystVideoInit: rc = coreUp(); break;
    case AmethystVideoSession: rc = session(false); break;
    case AmethystVideoPicture: rc = session(true); break;
    case AmethystVideoService: rc = publish(); break;
    }
    if (!rc) amethyst_video_stats[0] = (int32_t)stage;
    return rc;
}
void undoStep(void *, unsigned stage)
{
    if (stage == AmethystVideoInit) coreDown();
    if (stage == AmethystVideoDomain) domainDown();
}
uint32_t limitOf()
{
    uint32_t value = 0;
    if (IORegistryEntry *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane)) {
        OSData *data = OSDynamicCast(OSData, chosen->getProperty("amethyst-video"));
        if (data && data->getLength() == 4) memcpy(&value, data->getBytesNoCopy(), 4);
        chosen->release();
    }
    uint32_t argument = 0;
    if (PE_parse_boot_argn("avid", &argument, sizeof argument)) value = argument;
    return value > AmethystVideoService ? 0 : value;
}
void stageThread(void *, wait_result_t)
{
    thread_set_thread_name(current_thread(), "amethyst-video");
    const struct amethyst_video_steps steps = {nullptr, runStep, undoStep};
    const struct amethyst_video_result r = amethyst_video_run(&steps, (uint32_t)amethyst_video_stats[3]);
    amethyst_video_stats[1] = (int32_t)r.failed;
    amethyst_video_stats[2] = r.error;
    IOLog("amethyst-video: limit %u passed %u failed %u error %d undone %x\n", r.limit, r.passed, r.failed, r.error, r.undone);
    thread_terminate(current_thread());
}
}  // namespace

// The shared owner arms its request side when a client is wanted (AmethystWpssRemote.cpp, beside amethyst_modem_wanted).
extern "C" int amethyst_video_wanted(void) {return limitOf() >= AmethystVideoPower;}

// Once, from the touch snapshot's late round. Without the switch nothing is mapped or allocated.
extern "C" void amethyst_video_start(void)
{
    static bool started;
    if (started) return;
    started = true;
    const uint32_t limit = limitOf();
    if (!limit) return;
    amethyst_video_stats[3] = (int32_t)limit;
    vp = static_cast<Video *>(IOMallocData(sizeof(Video)));
    if (!vp) {amethyst_video_stats[1] = 1; amethyst_video_stats[2] = -ENOMEM; return;}
    memset(static_cast<void *>(vp), 0, sizeof *vp);
    v.lock = IOLockAlloc();
    v.irqLock = IOSimpleLockAlloc();
    v.vpuIo = {nullptr, vpuRead, vpuWrite, delayUs};
    v.ccIo = {nullptr, ccRead, ccWrite, delayUs};
    thread_t thread = nullptr;
    if (!v.lock || !v.irqLock || !mapWindow(v.vpu, QCOM_IRIS_BASE, QCOM_IRIS_SIZE) || !mapWindow(v.gcc, AMETHYST_VIDEO_GCC_BASE + kGccPage, 0x1000) ||
        !mapWindow(v.videocc, AMETHYST_VIDEO_CC_BASE, AMETHYST_VIDEO_CC_SIZE) || !mapWindow(v.smmu, AMETHYST_VIDEO_SMMU_BASE, AMETHYST_VIDEO_SMMU_SIZE) ||
        kernel_thread_start(stageThread, nullptr, &thread) != KERN_SUCCESS) {
        amethyst_video_stats[1] = 1; amethyst_video_stats[2] = -ENOMEM;
        return;
    }
    thread_deallocate(thread);
}
