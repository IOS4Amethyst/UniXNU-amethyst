// SPDX-License-Identifier: GPL-2.0-only
// The camera block, before any sensor (CAMERA-RND.md). /chosen amethyst-camera=1: power and clocks on, read the version registers, off again.
// =2: also one test picture from the hardware's own generator into memory. Once, 60 s after the start; the result goes to the log. No sensor,
// lens or LED is touched. Nothing runs without the switch. (GPL because it uses the video driver's SMMU table code.)
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <kern/thread.h>
#include <sys/errno.h>
#include "../SmmuTableLock.h"
#include "AmethystVideoSmmu.h"
#include "CameraClock.h"
#include "CameraRaw.h"
#include "QcomIrisMmu.h"
extern "C" {
bool amethyst_chosen_u32(const char *name, uint32_t *value);
void amethyst_camera_start(void);
void amethyst_sensor_log(const char *line) __attribute__((weak_import));
int amethyst_shared_ready(void) __attribute__((weak_import));
int amethyst_shared_rails(uint32_t client, const char *a, uint32_t level_a, const char *b, uint32_t level_b) __attribute__((weak_import));
int amethyst_shared_mm1(uint32_t client, bool on) __attribute__((weak_import));
}
namespace {
constexpr uint32_t kClient = 4;                                     // ModemShared.h: 0 WPSS, 1 modem, 2 IPA; 3 video
constexpr uint16_t kSids[2] = {0x880, 0x8a0}, kMasks[2] = {0, 0};     // msm_cam_smmu_tfe: 0x880 and 0x8a0
constexpr uint32_t kWidth = 1280, kHeight = 720, kBytes = kWidth * kHeight, kRoom = 1u << 20;
struct Regs {IOMemoryMap *map; volatile uint8_t *va; uint64_t size;} gCam, gCc, gGcc, gSmmu;
uint32_t gStage;

void barrier() {__asm__ volatile("dsb sy" ::: "memory");}
bool mapRegs(Regs &r, uint64_t base, uint64_t size) {
    IODeviceMemory *memory = IODeviceMemory::withRange(base, size);
    r.map = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    OSSafeReleaseNULL(memory);
    r.va = r.map ? reinterpret_cast<volatile uint8_t *>(r.map->getVirtualAddress()) : nullptr;
    r.size = size;
    return r.va;
}
// Plain loads and stores: the hypervisor emulates the SMMU's registers and needs the simple forms (package/video/AmethystVideo.cpp).
uint32_t rd(const Regs &r, uint64_t at) {uint32_t v; __asm__ volatile("ldr %w0, [%1]" : "=r"(v) : "r"(r.va + at) : "memory"); return v;}
void wr(const Regs &r, uint64_t at, uint32_t v) {__asm__ volatile("str %w0, [%1]" :: "r"(v), "r"(r.va + at) : "memory"); barrier();}
void delayUs(void *, unsigned us) {IODelay(us);}
uint32_t clockRead(void *, enum CameraWindow w, uint32_t o) {return rd(w == CameraGcc ? gGcc : gCc, o);}
void clockWrite(void *, enum CameraWindow w, uint32_t o, uint32_t v) {wr(w == CameraGcc ? gGcc : gCc, o, v);}
uint32_t camRead(void *, uint32_t o) {return rd(gCam, o);}
void camWrite(void *, uint32_t o, uint32_t v) {wr(gCam, o, v);}
uint32_t smmuRead(void *, uint32_t o) {return rd(gSmmu, o);}
void smmuWrite(void *, uint32_t o, uint32_t v) {wr(gSmmu, o, v);}
int kitRead32(void *, size_t at, uint32_t *v) {if (at + 4 > gSmmu.size) return 1; *v = rd(gSmmu, at); return 0;}
int kitWrite32(void *, size_t at, uint32_t v) {if (at + 4 > gSmmu.size) return 1; wr(gSmmu, at, v); return 0;}
int kitRead64(void *, size_t at, uint64_t *v) {
    if (at + 8 > gSmmu.size || (at & 7)) return 1;
    __asm__ volatile("ldr %0, [%1]" : "=r"(*v) : "r"(gSmmu.va + at) : "memory");
    return 0;
}
int kitWrite64(void *, size_t at, uint64_t v) {
    if (at + 8 > gSmmu.size || (at & 7)) return 1;
    __asm__ volatile("str %0, [%1]" :: "r"(v), "r"(gSmmu.va + at) : "memory");
    barrier();
    return 0;
}
int kitBarrier(void *) {barrier(); return 0;}
void log(const char *line) {if (amethyst_sensor_log) amethyst_sensor_log(line);}

// The few table pages one small buffer needs, uncached, so the SMMU reads what was written.
struct Tables {
    enum {Most = 16};
    struct {uint64_t physical; volatile uint64_t *mapping; IOBufferMemoryDescriptor *memory;} page[Most];
    size_t count;
    uint64_t limit;
    static int allocate(void *cookie, uint64_t *physical, volatile uint64_t **mapping) {
        auto *t = static_cast<Tables *>(cookie);
        if (t->count == Most) return 1;
        IOBufferMemoryDescriptor *m = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
            (IOOptionBits)kIODirectionInOut | (IOOptionBits)kIOMemoryPhysicallyContiguous | (IOOptionBits)kIOMapInhibitCache, 4096, (t->limit - 1) & ~UINT64_C(4095));
        if (!m) return 1;
        if (m->prepare() != kIOReturnSuccess) {m->release(); return 1;}
        const uint64_t at = m->getPhysicalSegment(0, nullptr, kIOMemoryMapperNone);
        auto *words = static_cast<volatile uint64_t *>(m->getBytesNoCopy());
        if (!at || (at & 4095) || at >= t->limit || !words) {m->complete(); m->release(); return 1;}
        for (unsigned i = 0; i < 512; ++i) words[i] = 0;
        barrier();
        t->page[t->count++] = {at, words, m};
        *physical = at;
        *mapping = words;
        return 0;
    }
    static volatile uint64_t *find(void *cookie, uint64_t physical) {
        auto *t = static_cast<Tables *>(cookie);
        for (size_t i = 0; i < t->count; ++i) if (t->page[i].physical == physical) return t->page[i].mapping;
        return nullptr;
    }
    static int overlaps(void *cookie, uint64_t physical, uint64_t bytes) {
        auto *t = static_cast<Tables *>(cookie);
        for (size_t i = 0; i < t->count; ++i) if (t->page[i].physical < physical + bytes && physical < t->page[i].physical + 4096) return 1;
        return 0;
    }
    void release() {for (size_t i = 0; i < count; ++i) {page[i].memory->complete(); page[i].memory->release();} count = 0;}
};
int publish(void *, volatile uint64_t *, size_t) {barrier(); return 0;}
void *hostAllocate(void *, size_t bytes) {return IOMallocData(bytes);}
void hostRelease(void *, void *memory, size_t bytes) {IOFreeData(memory, bytes);}

struct Domain {Tables tables; ArmSmmu4KTablePages provider; struct amethyst_video_smmu_domain route; struct qcom_iris_mmu mmu;} *gDomain;
// The camera's two streams get tables of their own that hold the picture's buffer and nothing else: a wrong address faults, it cannot hit memory.
int domainUp(uint64_t physical, uint32_t *address) {
    const struct amethyst_video_smmu_io io = {nullptr, smmuRead, smmuWrite};
    Domain &d = *gDomain;
    SmmuTableLock lock;
    int rc = amethyst_video_smmu_pick(&io, kSids, kMasks, 2, &d.route);
    if (rc) return rc;
    static const uint8_t bits[6] = {32, 36, 40, 42, 44, 48};
    const unsigned code = (d.route.id2 >> 4) & 15, output = code < 6 ? bits[code] : 0;
    if (!output) return -ENOTSUP;
    d.tables.limit = UINT64_C(1) << output;
    d.provider = {&d.tables, Tables::allocate, Tables::find, Tables::overlaps};
    const struct qcom_iris_mmu_memory memory = {nullptr, hostAllocate, hostRelease};
    const ArmSmmu4KLiveVisibility visibility = {nullptr, publish};
    const ArmSmmu4KIo kit = {nullptr, (size_t)AMETHYST_VIDEO_SMMU_SIZE, kitRead32, kitRead64, kitWrite32, kitWrite64, kitBarrier};
    rc = qcom_iris_mmu_prepare(&d.mmu, &memory, &d.provider, &visibility, output);
    if (!rc) rc = qcom_iris_mmu_program(&d.mmu, &kit, d.route.bank, d.route.asid, 1000);
    if (!rc) rc = amethyst_video_smmu_route(&io, &d.route);
    lock.release();
    const struct qcom_iris_segment segment = {physical, kRoom};
    return rc ? rc : qcom_iris_mmu_map(&d.mmu, &segment, 1, 4096, address);
}
bool domainDown() {
    const struct amethyst_video_smmu_io io = {nullptr, smmuRead, smmuWrite};
    Domain &d = *gDomain;
    if (d.route.routed) {SmmuTableLock lock; amethyst_video_smmu_unroute(&io, &d.route);}
    if (d.mmu.programmed && qcom_iris_mmu_disable(&d.mmu)) return false;      // still in use: the tables and the buffer stay
    if (d.mmu.memory.allocate) qcom_iris_mmu_free(&d.mmu);
    d.tables.release();
    return true;
}
void picture(char (&line)[2][120]) {
    IOBufferMemoryDescriptor *m = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
        (IOOptionBits)kIODirectionInOut | (IOOptionBits)kIOMemoryPhysicallyContiguous | (IOOptionBits)kIOMapInhibitCache, kRoom, 0xfffff000ull | 0xf00000000ull);
    if (m && m->prepare() != kIOReturnSuccess) OSSafeReleaseNULL(m);
    gDomain = m ? static_cast<Domain *>(IOMallocZeroData(sizeof(Domain))) : nullptr;
    if (!gDomain) {snprintf(line[0], sizeof line[0], "[camera] picture: no memory"); if (m) {m->complete(); m->release();} return;}
    auto *bytes = static_cast<volatile uint8_t *>(m->getBytesNoCopy());
    for (uint32_t i = 0; i < kRoom; i += 8) *reinterpret_cast<volatile uint64_t *>(bytes + i) = 0xa5a5a5a5a5a5a5a5ull;
    barrier();
    uint32_t address = 0;
    const int vote = amethyst_shared_mm1 ? amethyst_shared_mm1(kClient, true) : -ENXIO;
    const int up = vote ? vote : domainUp(m->getPhysicalSegment(0, nullptr, kIOMemoryMapperNone), &address);
    struct CameraRawResult r = {};
    const struct CameraIo io = {nullptr, camRead, camWrite, delayUs};
    const bool ok = !up && camera_raw_capture(&io, address, kWidth, kHeight, &r);
    const uint32_t fault = up ? 0 : rd(gSmmu, (gDomain->route.pages + gDomain->route.bank) * 4096 + 0x58);
    const bool down = domainDown();
    if (amethyst_shared_mm1) (void)amethyst_shared_mm1(kClient, false);
    // Colour bars are upright: every second row is the same. "left" counts bytes nobody wrote, "past" ones written behind the picture.
    uint32_t differ = 0, left = 0, past = 0;
    for (uint32_t y = 2; y < kHeight; ++y) for (uint32_t x = 0; x < kWidth; ++x) differ += bytes[y * kWidth + x] != bytes[(y & 1) * kWidth + x];
    for (uint32_t i = 0; i < kBytes; ++i) left += bytes[i] == 0xa5;
    for (uint32_t i = kBytes; i < kRoom; ++i) past += bytes[i] != 0xa5;
    snprintf(line[0], sizeof line[0], "[camera] pic ok=%d step=%u smmu=%d fsr=%x bus=%x top=%x/%x rx=%x path=%x size=%x at=%x v=%x o=%x", ok, r.step, up, fault,
             r.bus[0], r.top[0], r.top[2], r.rx, r.path, r.measured, r.address - address, r.violation, r.overflow);
    int n = snprintf(line[1], sizeof line[1], "[camera] bars differ=%u left=%u past=%u rows", differ, left, past);
    for (unsigned row = 0; row < 2; ++row) for (unsigned bar = 0; bar < 8 && n < 100; ++bar)
        n += snprintf(line[1] + n, sizeof line[1] - n, "%s%02x%02x", bar ? "" : " ", bytes[row * kWidth + bar * 160 + 80], bytes[row * kWidth + bar * 160 + 81]);
    if (down) {m->complete(); m->release(); IOFreeData(gDomain, sizeof(Domain)); gDomain = nullptr;}
}
void cameraThread(void *, wait_result_t) {
    IOSleep(60000);
    char line[3][120] = {};
    for (unsigned i = 0; i < 60 && !(amethyst_shared_ready && amethyst_shared_ready() == 1); ++i) IOSleep(1000);
    if (!amethyst_shared_ready || amethyst_shared_ready() != 1 || !mapRegs(gGcc, 0x124000, 0x4000) || !mapRegs(gCc, CAMERA_CC_BASE, CAMERA_CC_SIZE) ||
        !mapRegs(gCam, CAMERA_BASE, CAMERA_SIZE) || !mapRegs(gSmmu, AMETHYST_VIDEO_SMMU_BASE, AMETHYST_VIDEO_SMMU_SIZE))
        snprintf(line[0], sizeof line[0], "[camera] not started");
    else {
        gGcc.va += CAMERA_GCC_BASE - 0x124000;
        const struct CameraClockIo clockIo = {nullptr, clockRead, clockWrite, delayUs};
        struct CameraClock clock = {};
        const int rails = amethyst_shared_rails(kClient, "mx.lvl", CAMERA_LEVEL_MX, "cx.lvl", CAMERA_LEVEL_CX);
        if (!rails && camera_clock_on(&clockIo, &clock)) {
            struct CameraVersions v = {};
            const struct CameraIo io = {nullptr, camRead, camWrite, delayUs};
            camera_versions(&io, &v);
            char pic[2][120] = {};
            if (gStage >= 2) picture(pic);
            memcpy(line[1], pic[0], sizeof pic[0]);
            memcpy(line[2], pic[1], sizeof pic[1]);
            camera_clock_off(&clockIo, &clock);
            snprintf(line[0], sizeof line[0], "[camera] on cpas=%x csid=%x tfe=%x bus=%x tpg=%x", v.cpas, v.csid, v.tfe, v.bus, v.tpg);
        } else snprintf(line[0], sizeof line[0], "[camera] rails=%d step=%u at=%x value=%x", rails, clock.step, clock.offset, clock.value);
        (void)amethyst_shared_rails(kClient, "cx.lvl", 0, "mx.lvl", 0);
    }
    for (unsigned i = 0; i < 60; ++i) {      // the log is a ring
        for (const auto &one : line) if (one[0]) log(one);
        IOSleep(60000);
    }
    thread_terminate(current_thread());
}
} // namespace
extern "C" void amethyst_camera_start(void) {
    static volatile uint32_t once;
    if (__atomic_exchange_n(&once, 1u, __ATOMIC_ACQ_REL) || !amethyst_chosen_u32("amethyst-camera", &gStage) || !gStage) return;
    thread_t thread;
    if (kernel_thread_start(cameraThread, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
}
