// SPDX-License-Identifier: BSD-2-Clause-Patent
// amethyst: the thread that lends the WPSS bring-up (WpssProbe.cpp, filipnavara/UniXNU-asteroids 1913e0d) what AsteroidsRemote.h asks
// for. asteroids runs it on its audio DSP thread (package/AdspProbe.cpp); amethyst starts no DSP, so this is that file's thread with the DSP
// half taken out: the IPCC line, the AOSS mailbox, the RPMh TCS 1 votes, the SMEM window and its hardware mutex, the PAS image loader and
// the event wait, then asteroids_wpss_run() and the WPSS's doorbells for the rest of the boot. The SoC values are asteroids' (SM7635, the
// same SoC; amethyst's stock devicetree has the same IPCC 0x405000 / SPI 229, AOSS 0xc300000, RSC 0x17a20000, cmd-db 0x81c60000, SMEM
// 0x81d00000 and TCSR mutex 3, PLAN-wifi.md section 14.1 of TheTechGuy69/UniXNU-amethyst log-routea).
//
// Without armcpu_spi_attach (or when the IPCC line cannot be attached) the thread polls: every event bit is assumed every 5 ms, and the
// IPCC receive queue is drained by the thread itself. wifi-remote-poll=1 forces that.
//
// [0] stage (negative: the step that failed), [1] last error, [2] IPCC interrupts, [3] IPCC ids drained, [4] QMP state, [5] RSC DRV id,
// [6] TCS 1 done interrupts, [7] polling (1) or interrupts (0), [8] last SCM x0, [9] its x1, [10] PAS boots, [11] cmd-db read (1)
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <kern/thread.h>
#include <sys/errno.h>
#include <pexpert/pexpert.h>
extern "C" {
#include "QcomMdt.h"
#include "QcomQmp.h"
#include "QcomRpmh.h"
#include "QcomScm.h"
#include "QcomSmem.h"
int sheng_fw_open(const char *path, void **handle, uint64_t *size);
int sheng_fw_read(void *handle, uint64_t offset, void *to, size_t length);
void sheng_fw_close(void *handle);
}
#include "AsteroidsRemote.h"

extern "C" int armcpu_spi_attach(uint32_t, bool, void (*)(void *), void *, uint32_t *, uint64_t *) __attribute__((weak_import));
extern "C" {volatile int32_t amethyst_wpss_remote_stats[12];}

namespace {
enum Stage {StMapped = 1, StIrq = 2, StQmp = 3, StCmdDb = 4, StRunning = 5};
constexpr uint64_t kSmem = 0x81d00000, kSmemSize = 0x200000, kMutex = 0x1f40000 + 3 * 0x1000, kIpcc = 0x405000, kAoss = 0xc300000;
constexpr uint64_t kRscDrv = 0x17a20000, kRscTcs = 0xd00, kCmdDb = 0x81c60000, kCmdDbSize = 0x20000;
constexpr uint32_t kSpiIpcc = 229, kSpiRsc = 5;
constexpr uint32_t kEvAop = 4, kEvRsc = 8, kEvWpss = 32, kEvAll = kEvAop | kEvRsc | kEvWpss;
constexpr unsigned kTcs = 1;     // active TCS 1: the touch votes use TCS 2, AsteroidsWifi.cpp's rails TCS 0 on amethyst
constexpr uint32_t kPollMs = 5;

struct Window {IOMemoryMap *map; volatile uint8_t *va;};
bool mapWindow(Window &w, uint64_t base, uint64_t size, IOOptionBits cache = kIOMapInhibitCache) {
    IODeviceMemory *memory = IODeviceMemory::withRange(base, size);
    w.map = memory ? memory->map(kIOMapAnywhere | cache) : nullptr;
    if (memory) memory->release();
    w.va = w.map ? reinterpret_cast<volatile uint8_t *>(w.map->getVirtualAddress()) : nullptr;
    return w.va != nullptr;
}
void unmap(Window &w) {if (w.map) w.map->release(); w = {};}
uint32_t rd(const Window &w, uint64_t at) {return *reinterpret_cast<volatile uint32_t *>(w.va + at);}
void wr(const Window &w, uint64_t at, uint32_t value) {*reinterpret_cast<volatile uint32_t *>(w.va + at) = value; __asm__ volatile("dsb sy" ::: "memory");}
void fail(int step, int error) {amethyst_wpss_remote_stats[1] = error; amethyst_wpss_remote_stats[0] = -step;}
void stage(int value) {amethyst_wpss_remote_stats[0] = value;}

Window gSmemW, gMutex, gIpcc, gAoss, gRsc;
QcomSmem gSmem;
QcomQmp gQmp;
QcomRscLayout gLayout;
uint32_t gRscIrqBits;
volatile uint32_t gPending, gRscDone;
bool gPoll;

void wake(uint32_t bits) {
    __atomic_fetch_or(&gPending, bits, __ATOMIC_RELEASE);
    thread_wakeup((event_t)&gPending);
}

// ---- interrupts: acknowledge, record, wake (in polling mode the thread calls drainIpcc itself) ----
uint32_t drainIpcc() {
    uint32_t bits = 0;
    for (unsigned n = 0; n < 32; ++n) {
        const uint32_t id = rd(gIpcc, QCOM_IPCC_RECV_ID);
        if (id == QCOM_IPCC_NONE) break;
        wr(gIpcc, QCOM_IPCC_RECV_CLEAR, id);
        amethyst_wpss_remote_stats[3] = amethyst_wpss_remote_stats[3] + 1;
        if (id == qcom_ipcc_id(QCOM_IPCC_CLIENT_AOP, QCOM_IPCC_SIGNAL_GLINK_QMP)) bits |= kEvAop;
        else if ((id >> 16) == asteroids_remote::kIpccWpss) bits |= kEvWpss;
    }
    return bits;
}
void ipccIrq(void *) {
    const uint32_t bits = drainIpcc();
    amethyst_wpss_remote_stats[2] = amethyst_wpss_remote_stats[2] + 1;
    if (bits) wake(bits);
}
void rscIrq(void *) {
    const uint32_t status = rd(gRsc, kRscTcs + gLayout.irq_status) & gRscIrqBits;
    if (!status) return;
    wr(gRsc, kRscTcs + gLayout.irq_clear, status);
    __atomic_fetch_or(&gRscDone, status, __ATOMIC_RELEASE);
    amethyst_wpss_remote_stats[6] = amethyst_wpss_remote_stats[6] + 1;
    wake(kEvRsc);
}

// Waits for an event up to ms milliseconds; returns the event bits (0: the deadline passed). Polling: at most kPollMs, then every bit.
uint32_t waitEvents(uint32_t ms) {
    if (gPoll && ms > kPollMs) ms = kPollMs;
    uint32_t bits = __atomic_exchange_n(&gPending, 0, __ATOMIC_ACQ_REL);
    if (!bits) {
        assert_wait_timeout((event_t)&gPending, THREAD_UNINT, ms, kMillisecondScale);
        bits = __atomic_exchange_n(&gPending, 0, __ATOMIC_ACQ_REL);
        if (bits) clear_wait(current_thread(), THREAD_AWAKENED);
        else {thread_block(THREAD_CONTINUE_NULL); bits = __atomic_exchange_n(&gPending, 0, __ATOMIC_ACQ_REL);}
    }
    if (gPoll) bits |= drainIpcc() | kEvAll;
    return bits;
}

void ring(uint32_t client, uint32_t signal) {wr(gIpcc, QCOM_IPCC_SEND, qcom_ipcc_id(client, signal));}
void kickAop(void *) {ring(QCOM_IPCC_CLIENT_AOP, QCOM_IPCC_SIGNAL_GLINK_QMP);}

bool lockSmem() {
    for (unsigned i = 0; i < 1000; ++i) {
        wr(gMutex, 0, 1);
        if (rd(gMutex, 0) == 1) return true;
        IODelay(10);
    }
    return false;
}
void unlockSmem() {wr(gMutex, 0, 0);}

void service(uint32_t bits) {
    if (bits & kEvAop) qcom_qmp_step(&gQmp);
    if (bits & kEvWpss) asteroids_wpss_service();
}
template <typename F> bool waitUntil(uint32_t ms, F done) {
    uint64_t deadline;
    clock_interval_to_deadline(ms, kMillisecondScale, &deadline);
    while (!done()) {
        const uint64_t now = mach_absolute_time();
        if (now >= deadline) return done();
        uint64_t left = 0;
        absolutetime_to_nanoseconds(deadline - now, &left);
        service(waitEvents((uint32_t)(left / 1000000) + 1));
    }
    return true;
}

// ---- RPMh: one active request for two resources through TCS 1, then up to 100 ms for its done interrupt (or a look at the status) ----
uint8_t *gDb;
bool gDbRead;
bool readCmdDb() {
    if (gDbRead) return true;
    if (!gDb && !(gDb = static_cast<uint8_t *>(IOMallocData(kCmdDbSize)))) return false;   // heap: the kernel's __DATA is tight
    Window db = {};
    if (!mapWindow(db, kCmdDb, kCmdDbSize)) return false;
    for (uint64_t i = 0; i < kCmdDbSize; i += 4) {const uint32_t w = rd(db, i); memcpy(gDb + i, &w, 4);}
    unmap(db);
    gDbRead = true;
    amethyst_wpss_remote_stats[11] = 1;
    return true;
}
int voteResources(const QcomRpmhResource &ra, const QcomRpmhResource &rb, uint32_t va, uint32_t vb) {
    if (!gRscIrqBits) {
        gRscIrqBits = 1u << kTcs;
        wr(gRsc, kRscTcs + 0, rd(gRsc, kRscTcs + 0) | gRscIrqBits);  // IRQ_ENABLE for our TCS
    }
    const uint32_t addresses[2] = {ra.address, rb.address}, values[2] = {va, vb};
    QcomRpmhWrite writes[16];
    const unsigned n = qcom_rpmh_active_request(&gLayout, kTcs, addresses, values, 2, writes, 16);
    if (!n) return -22;
    __atomic_store_n(&gRscDone, 0, __ATOMIC_RELEASE);
    for (unsigned i = 0; i < n; ++i) wr(gRsc, kRscTcs + writes[i].offset, writes[i].value);
    uint64_t deadline;
    clock_interval_to_deadline(100, kMillisecondScale, &deadline);
    while (!(__atomic_load_n(&gRscDone, __ATOMIC_ACQUIRE) & gRscIrqBits) && mach_absolute_time() < deadline) {
        if (rd(gRsc, kRscTcs + gLayout.irq_status) & gRscIrqBits) {   // seen without (or before) the interrupt
            wr(gRsc, kRscTcs + gLayout.irq_clear, gRscIrqBits);
            __atomic_fetch_or(&gRscDone, gRscIrqBits, __ATOMIC_RELEASE);
            break;
        }
        service(waitEvents(gPoll ? 1 : 20));
    }
    const unsigned m = qcom_rpmh_finish(&gLayout, kTcs, writes, 16);
    for (unsigned i = 0; i < m; ++i) wr(gRsc, kRscTcs + writes[i].offset, writes[i].value);
    return 0;
}

// ---- secure world calls ----
struct ScmResult {int64_t x0; uint64_t x1;};
ScmResult scm(uint32_t command, uint32_t arginfo, uint64_t a, uint64_t b, uint64_t c) {
    ScmResult result = {-1, 0};
    for (unsigned busy = 0; busy < 20; ++busy) {
        uint64_t function = qcom_scm_fn(QCOM_SCM_SVC_PIL, command), session = 0;
        unsigned resumes = 0;
        for (;;) {
            register uint64_t x0 __asm__("x0") = function, x1 __asm__("x1") = arginfo, x2 __asm__("x2") = a, x3 __asm__("x3") = b,
                              x4 __asm__("x4") = c, x5 __asm__("x5") = 0, x6 __asm__("x6") = session, x7 __asm__("x7") = 0;
            __asm__ volatile("smc #0" : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3), "+r"(x4), "+r"(x5), "+r"(x6), "+r"(x7)
                             :: "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "memory");
            result = {(int64_t)x0, x1};
            if ((int64_t)x0 != QCOM_SCM_INTERRUPTED || ++resumes > 100000) break;
            function = QCOM_SCM_INTERRUPTED;
            session = x6;
        }
        if (result.x0 != QCOM_SCM_V2_EBUSY) break;
        IOSleep(30);
    }
    amethyst_wpss_remote_stats[8] = (int32_t)result.x0;
    amethyst_wpss_remote_stats[9] = (int32_t)result.x1;
    return result;
}
bool scmOk(const ScmResult &r) {return r.x0 == 0 && r.x1 == 0;}

void cleanToPoc(const void *start, size_t length) {
    uint64_t ctr;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    const uintptr_t line = static_cast<uintptr_t>(4) << ((ctr >> 16) & 15);
    for (uintptr_t a = reinterpret_cast<uintptr_t>(start) & ~(line - 1); a < reinterpret_cast<uintptr_t>(start) + length; a += line)
        __asm__ volatile("dc civac, %0" :: "r"(a) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
}

// ---- a PAS image: parsed from its file, metadata handed over, segments written into the carveout ----
struct Image {void *file; uint64_t size; QcomMdtImage mdt; IOBufferMemoryDescriptor *meta;};
Image *gImage;   // a few KiB of header table: heap, once
int fileRead(void *context, uint64_t offset, void *to, size_t length) {return sheng_fw_read(context, offset, to, length);}
void release(Image &image) {
    if (image.file) sheng_fw_close(image.file);
    if (image.meta) image.meta->release();
    image.file = nullptr; image.meta = nullptr;
}
int authenticateHeader(Image &image, uint32_t pas, uint64_t base) {
    const uint64_t bytes = qcom_mdt_metadata_size(&image.mdt);
    image.meta = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task, (IOOptionBits)kIODirectionInOut | (IOOptionBits)kIOMemoryPhysicallyContiguous,
                                                                 bytes, 0xfffffffffffff000ull);
    if (!image.meta || image.meta->prepare() != kIOReturnSuccess) return -12;
    uint8_t *va = static_cast<uint8_t *>(image.meta->getBytesNoCopy());
    if (qcom_mdt_metadata(&image.mdt, fileRead, image.file, va, bytes)) return -5;
    cleanToPoc(va, bytes);
    const uint64_t phys = image.meta->getPhysicalSegment(0, nullptr, kIOMemoryMapperNone);
    if (!scmOk(scm(QCOM_SCM_PAS_INIT_IMAGE, qcom_scm_args(2, QCOM_SCM_VAL, QCOM_SCM_RW, 0), pas, phys, 0))) return -1;
    if (image.mdt.relocatable &&
        !scmOk(scm(QCOM_SCM_PAS_MEM_SETUP, qcom_scm_args(3, 0, 0, 0), pas, base, qcom_mdt_span(&image.mdt))))
        return -2;
    return 0;
}
// The carve-out is mapped write-combined (non-cacheable): the kernel's memcpy/bzero use unaligned stores and dc zva there,
// which take an alignment fault (gpu13: bzero of a WPSS segment's tail at ...1928, ESR 0x96000061). Aligned stores only.
void regionWrite(uint8_t *to, const uint8_t *from, size_t n) {
    size_t i = 0;
    for (; i < n && (reinterpret_cast<uintptr_t>(to + i) & 7); ++i) *reinterpret_cast<volatile uint8_t *>(to + i) = from ? from[i] : 0;
    for (; n - i >= 8; i += 8) {
        uint64_t v = 0;
        if (from) memcpy(&v, from + i, 8);
        *reinterpret_cast<volatile uint64_t *>(to + i) = v;
    }
    for (; i < n; ++i) *reinterpret_cast<volatile uint8_t *>(to + i) = from ? from[i] : 0;
}
int loadSegments(Image &image, uint64_t base, uint64_t size) {
    Window region = {};
    if (!mapWindow(region, base, size, kIOMapWriteCombineCache)) return -12;
    constexpr size_t kChunk = 256 * 1024;
    uint8_t *bounce = static_cast<uint8_t *>(IOMallocData(kChunk));
    int rc = bounce ? 0 : -12;
    for (unsigned i = 0; !rc && i < image.mdt.count; ++i) {
        const QcomMdtSegment &s = image.mdt.segment[i];
        uint64_t at = 0;
        if (!s.load) continue;
        if (qcom_mdt_place(&image.mdt, i, base, size, &at)) {rc = -7; break;}
        uint8_t *to = const_cast<uint8_t *>(region.va) + at;
        for (uint64_t done = 0; !rc && done < s.file_size;) {
            const size_t n = s.file_size - done < kChunk ? (size_t)(s.file_size - done) : kChunk;
            if (sheng_fw_read(image.file, s.file_offset + done, bounce, n)) {rc = -5; break;}
            regionWrite(to + done, bounce, n);
            done += n;
        }
        if (!rc && s.memory_size > s.file_size) regionWrite(to + s.file_size, nullptr, (size_t)(s.memory_size - s.file_size));
    }
    __asm__ volatile("dsb sy" ::: "memory");
    if (bounce) IOFreeData(bounce, kChunk);
    unmap(region);
    return rc;
}

// ---- the thread ----
bool attachIrqs() {
    unsigned poll = 0;
    PE_parse_boot_argn("wifi-remote-poll", &poll, sizeof poll);
    if (!poll && armcpu_spi_attach) {
        int rc = 0;
        for (unsigned tries = 0;; ++tries) {  // the GIC driver may not have started yet
            rc = armcpu_spi_attach(32 + kSpiIpcc, false, ipccIrq, nullptr, nullptr, nullptr);
            if (rc != kIOReturnNotReady || tries == 240) break;
            IOSleep(250);
        }
        if (!rc) {
            armcpu_spi_attach(32 + kSpiRsc, false, rscIrq, nullptr, nullptr, nullptr);   // optional: votes also look at the status
            gPoll = false;
        } else {
            amethyst_wpss_remote_stats[1] = rc;
            gPoll = true;
        }
    } else {
        gPoll = true;
    }
    amethyst_wpss_remote_stats[7] = gPoll;
    wr(gIpcc, QCOM_IPCC_RECV_ENABLE, qcom_ipcc_id(QCOM_IPCC_CLIENT_AOP, QCOM_IPCC_SIGNAL_GLINK_QMP));
    return true;
}

void remoteThread(void *, wait_result_t) {
    thread_set_thread_name(current_thread(), "amethyst-wpss");
    if (!mapWindow(gSmemW, kSmem, kSmemSize) || !mapWindow(gMutex, kMutex, 0x1000) || !mapWindow(gIpcc, kIpcc, 0x1000) ||
        !mapWindow(gAoss, kAoss, 0x1000) || !mapWindow(gRsc, kRscDrv, 0x10000)) {
        fail(StMapped, -12);
        return;
    }
    gSmem = {gSmemW.va, (uint32_t)kSmemSize};
    gLayout = qcom_rsc_layout(rd(gRsc, 0));
    amethyst_wpss_remote_stats[5] = (int32_t)rd(gRsc, 0);
    stage(StMapped);
    attachIrqs();
    stage(StIrq);

    qcom_qmp_init(&gQmp, reinterpret_cast<volatile uint32_t *>(gAoss.va), 0x400, kickAop, nullptr);
    for (int phase = 0; phase < 4 && qcom_qmp_step(&gQmp) > 0 && gQmp.state != QcomQmpOpen; ++phase)
        waitUntil(1000, [] {return qcom_qmp_step(&gQmp) == QcomQmpOpen || gQmp.state < 0;});
    amethyst_wpss_remote_stats[4] = gQmp.state;
    if (gQmp.state != QcomQmpOpen) {fail(StQmp, gQmp.state); return;}
    stage(StQmp);
    if (!readCmdDb()) {fail(StCmdDb, -12); return;}
    stage(StCmdDb);

    asteroids_wpss_run();  // WpssProbe.cpp: with wifi=2 or more, the WPSS and its GLINK edge; returns at once without it
    stage(StRunning);
    for (;;) {
        const bool pending = asteroids_wpss_pending() != 0;
        service(waitEvents(pending ? 1000 : 3600u * 1000u) | (pending ? kEvWpss : 0));
    }
}
}  // namespace

// ---- what the WPSS bring-up (WpssProbe.cpp) uses of this thread; called on this thread only ----
namespace asteroids_remote {
void ring(uint32_t client, uint32_t signal) {::ring(client, signal);}
void enableDoorbell(uint32_t client, uint32_t signal) {wr(gIpcc, QCOM_IPCC_RECV_ENABLE, qcom_ipcc_id(client, signal));}
bool waitUntil(uint32_t ms, bool (*done)(void *), void *context) {return ::waitUntil(ms, [&] {return done(context);});}
const QcomSmem &smem() {return gSmem;}
int allocItem(const QcomSmemPartition &part, uint16_t id, uint32_t size) {
    if (!lockSmem()) return -16;
    const int rc = qcom_smem_alloc(&gSmem, &part, id, size);
    unlockSmem();
    return rc == QcomSmemExists ? 0 : rc;
}
volatile uint8_t *item(const QcomSmemPartition &part, uint16_t id, uint32_t *size) {
    uint32_t at = 0, bytes = 0;
    if (qcom_smem_find(&gSmem, &part, id, &at, &bytes)) return nullptr;
    if (size) *size = bytes;
    return gSmemW.va + at;
}
int qmp(const char *message) {
    if (gQmp.state != QcomQmpOpen) return -19;
    const int rc = qcom_qmp_send(&gQmp, message);
    if (rc < 0) return rc;
    if (!::waitUntil(1000, [] {return qcom_qmp_step(&gQmp) == QcomQmpOpen;})) {qcom_qmp_abandon(&gQmp); return -60;}
    return 0;
}
int voteRails(const char *a, const char *b, uint32_t level_a, uint32_t level_b) {
    QcomRpmhResource ra, rb;
    uint32_t ia = 0, ib = 0;
    if (!gDb || !gDbRead) return -19;
    if (qcom_cmd_db_find(gDb, kCmdDbSize, a, &ra) || qcom_cmd_db_find(gDb, kCmdDbSize, b, &rb)) return -2;
    if (qcom_rpmh_level_index(&ra, level_a, &ia) || qcom_rpmh_level_index(&rb, level_b, &ib)) return -22;
    return voteResources(ra, rb, ia, ib);
}
int voteVrm(const char *name, uint32_t mv) {
    QcomRpmhResource r, e;
    if (!gDb || !gDbRead) return -19;
    if (qcom_cmd_db_find(gDb, kCmdDbSize, name, &r)) return -2;
    e = r;
    e.address = r.address + 4;
    return voteResources(r, e, mv, 1);
}
int pasBoot(const char *path, uint32_t pas, uint64_t base, uint64_t size, int32_t *kib, int32_t *scm_x0) {
    if (!gImage && !(gImage = static_cast<Image *>(IOMallocData(sizeof(Image))))) return -1;
    Image &image = *gImage;
    bzero(&image, sizeof image);
    int rc = sheng_fw_open(path, &image.file, &image.size);
    if (rc) {image.file = nullptr; return -1;}
    amethyst_wpss_remote_stats[10] = amethyst_wpss_remote_stats[10] + 1;
    if (kib) *kib = (int32_t)(image.size >> 10);
    if (qcom_mdt_parse(&image.mdt, image.size, fileRead, image.file)) {release(image); return -2;}
    rc = authenticateHeader(image, pas, base);
    if (scm_x0) *scm_x0 = amethyst_wpss_remote_stats[8];
    if (rc) {release(image); return rc == -1 || rc == -12 || rc == -5 ? -3 : -4;}
    if (loadSegments(image, base, size)) {pasShutdown(pas); release(image); return -5;}
    const ScmResult r = scm(QCOM_SCM_PAS_AUTH_AND_RESET, qcom_scm_args(1, 0, 0, 0), pas, 0, 0);
    if (scm_x0) *scm_x0 = (int32_t)r.x0;
    release(image);
    if (!scmOk(r)) {pasShutdown(pas); return -6;}
    return 0;
}
void pasShutdown(uint32_t pas) {scm(QCOM_SCM_PAS_SHUTDOWN, qcom_scm_args(1, 0, 0, 0), pas, 0, 0);}
void wakeWpss() {wake(kEvWpss);}
}  // namespace asteroids_remote

// Started once, from the touch snapshot's late round (as the old probe was): only with wifi=2 or more (WpssProbe.cpp's modes).
extern "C" void amethyst_wpss_remote_start(void) {
    unsigned mode = 0;
    if (!PE_parse_boot_argn("wifi", &mode, sizeof mode) || mode < 2 || amethyst_wpss_remote_stats[0]) return;
    stage(-100);   // claimed; the thread writes its own stage
    thread_t thread = nullptr;
    if (kernel_thread_start(remoteThread, nullptr, &thread) != KERN_SUCCESS) {fail(StMapped, -7); return;}
    thread_deallocate(thread);
}
