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
// adsp=1 surveys the audio DSP (reads only); adsp=2 also starts it (filipnavara/UniXNU-asteroids 1913e0d AdspProbe.cpp's DSP half, put
// back on this thread with amethyst's carve-outs: adspslpi_mem 0x9f300000 + 0x2e00000 and q6_adsp_dtb_mem 0x99280000 + 0x80000 from the
// stock devicetree volcano-reserved-memory.dtsi) and its GLINK edge, for the battery manager (ShengBattmgr.c, ShengBattery.cpp) and the
// IPC router's service locator (ShengQrtr.c). Firmware: the add-on's adsp.mdt/adsp.bNN and adsp_dtb.mdt/adsp_dtb.bNN (stored).
// The WPSS runs whether or not the DSP starts. Default adsp=0: nothing of the DSP half runs.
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
#include "QcomGlink.h"
#include "QcomMdt.h"
#include "QcomQmp.h"
#include "QcomRpmh.h"
#include "QcomScm.h"
#include "QcomSmem.h"
#include "QcomSmp2p.h"
#include "ShengAdsp.h"
void sheng_qrtr_start(void);
int sheng_fw_open(const char *path, void **handle, uint64_t *size);
int sheng_fw_read(void *handle, uint64_t offset, void *to, size_t length);
void sheng_fw_close(void *handle);
}
#include "AsteroidsRemote.h"
#include "../modem/ModemShared.h"

// The modem driver (package/modem/AmethystModem.cpp), when the build has it: 1 when it is switched on, and its doorbell (interrupt context).
extern "C" bool amethyst_chosen_u32(const char *name, uint32_t *value);   // AmethystChosen.cpp
extern "C" int amethyst_modem_wanted(void) __attribute__((weak_import));
extern "C" int amethyst_video_wanted(void) __attribute__((weak_import));   // package/video/AmethystVideo.cpp: 1 when its switch needs the rails
extern "C" void amethyst_modem_doorbell(uint32_t signal) __attribute__((weak_import));
extern "C" int armcpu_spi_attach(uint32_t, bool, void (*)(void *), void *, uint32_t *, uint64_t *) __attribute__((weak_import));
extern "C" {volatile int32_t amethyst_wpss_remote_stats[12];}
// The DSP half, as asteroids' AdspProbe.cpp numbers it (BootLog.c [adsp] row): [0] stage (see DspStage; negative: the step that failed),
// [1] last error, [2] IPCC interrupts, [3] the DSP's slave-kernel bits (-1 no item), [4] items (bit 0 SMP2P in 443, 1 out 429, 2 GLINK 478,
// 3 479, 4 480, 8 our partition, 9 global partition), [5] AOSS link bits << 8, [6] RSC DRV id, [7] adsp KiB, [8] ms from the start call to
// "ready", [9] GLINK messages in, [10] out, [11] channels up (bit per client) | version agreed << 14 | link broken << 15, [12] channel
// opens nobody serves, [13] last SCM x0, [14] its x1, [15] votes: lcx index | lmx index << 8
extern "C" {volatile int32_t native_adsp_stats[16]; char native_adsp_text[96];}

namespace {
enum Stage {StMapped = 1, StIrq = 2, StQmp = 3, StCmdDb = 4, StRunning = 5};
constexpr uint64_t kSmem = 0x81d00000, kSmemSize = 0x200000, kMutex = 0x1f40000 + 3 * 0x1000, kIpcc = 0x405000, kAoss = 0xc300000;
constexpr uint64_t kRscDrv = 0x17a20000, kRscTcs = 0xd00, kCmdDb = 0x81c60000, kCmdDbSize = 0x20000;
constexpr uint32_t kSpiIpcc = 229, kSpiRsc = 5;
constexpr uint32_t kEvSmp2p = 1, kEvGlink = 2, kEvAop = 4, kEvRsc = 8, kEvSend = 16, kEvWpss = 32;
constexpr uint32_t kEvShared = 64;   // a request of another thread (ModemShared.h)
constexpr uint32_t kEvAll = kEvSmp2p | kEvGlink | kEvAop | kEvRsc | kEvSend | kEvWpss;
// The audio DSP (amethyst devicetree: remoteproc-adsp@03000000 qcom,volcano-adsp-pas, glink remote pid 2, IPCC client LPASS).
enum DspStage {
    DsSurveyed = 2, DsFirmware = 3, DsSmp2p = 4, DsDoorbells = 5, DsLoadState = 6, DsRails = 7, DsDtb = 8, DsLoaded = 9, DsStarted = 10,
    DsReady = 11, DsGlink = 12, DsChannel = 13,
};
constexpr uint64_t kAdspBase = 0x9f300000, kAdspSize = 0x2e00000, kDtbBase = 0x99280000, kDtbSize = 0x80000;
constexpr uint32_t kPasAdsp = 1, kPasDtb = 36, kRemotePid = 2, kItemIn = 443, kItemOut = 429, kItemCrash = 423;
constexpr uint32_t kItemGlinkDesc = 478, kItemGlinkTx = 479, kItemGlinkRx = 480, kGlinkFifo = 0x4000;
constexpr uint32_t kFatal = 1u << 0, kReady = 1u << 1, kHandover = 1u << 2;
constexpr unsigned kClients = 6, kQueue = 16;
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
void dspFail(int step, int error) {native_adsp_stats[1] = error; native_adsp_stats[0] = -step;}
void dspStage(int value) {native_adsp_stats[0] = value;}
void note(const char *prefix, const char *text) {
    size_t at = 0;
    for (; prefix[at] && at < sizeof native_adsp_text - 1; ++at) native_adsp_text[at] = prefix[at];
    for (size_t i = 0; text[i] && at < sizeof native_adsp_text - 1; ++i) native_adsp_text[at++] = text[i];
    native_adsp_text[at] = 0;
}
void stage(int value) {amethyst_wpss_remote_stats[0] = value;}

Window gSmemW, gMutex, gIpcc, gAoss, gRsc;
QcomSmem gSmem;
QcomQmp gQmp;
QcomRscLayout gLayout;
uint32_t gRscIrqBits;
volatile uint32_t gPending, gRscDone;
bool gPoll;
unsigned gAdspMode;   // boot argument adsp: 0 off, 1 survey, 2 start

// ---- DSP clients (ShengAdsp.h) ----
struct Message {uint32_t length; uint8_t data[SHENG_ADSP_MAX_MESSAGE];};
}  // namespace
struct ShengAdspChannel {
    char name[QCOM_GLINK_NAME];
    uint32_t intent_size, intent_count;
    int initiator;
    ShengAdspClient client;
    void *context;
    uint8_t *storage;
    QcomGlinkChannel *glink;
    Message *queue;  // kQueue slots
    uint32_t head, count;
};
namespace {
ShengAdspChannel gClients[kClients];
uint32_t gClientCount;
IOLock *gClientLock;
QcomSmemPartition gPart;
QcomSmp2p gP2p;
int gStopEntry = -1;
QcomGlink gGlink;
bool gGlinkStarted;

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
        else if (id == qcom_ipcc_id(QCOM_IPCC_CLIENT_LPASS, QCOM_IPCC_SIGNAL_SMP2P)) bits |= kEvSmp2p;
        else if (id == qcom_ipcc_id(QCOM_IPCC_CLIENT_LPASS, QCOM_IPCC_SIGNAL_GLINK_QMP)) bits |= kEvGlink;
        else if ((id >> 16) == asteroids_remote::kIpccWpss) bits |= kEvWpss;
        else if ((id >> 16) == SHARED_IPCC_MODEM && amethyst_modem_doorbell) amethyst_modem_doorbell(id & 0xffff);
    }
    return bits;
}
void ipccIrq(void *) {
    const uint32_t bits = drainIpcc();
    amethyst_wpss_remote_stats[2] = amethyst_wpss_remote_stats[2] + 1;
    native_adsp_stats[2] = native_adsp_stats[2] + 1;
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
void kickGlink(void *) {ring(QCOM_IPCC_CLIENT_LPASS, QCOM_IPCC_SIGNAL_GLINK_QMP);}
void kickSmp2p() {ring(QCOM_IPCC_CLIENT_LPASS, QCOM_IPCC_SIGNAL_SMP2P);}

bool lockSmem() {
    for (unsigned i = 0; i < 1000; ++i) {
        wr(gMutex, 0, 1);
        if (rd(gMutex, 0) == 1) return true;
        IODelay(10);
    }
    return false;
}
void unlockSmem() {wr(gMutex, 0, 0);}

void serviceSmp2p();
void serviceDspGlink();
void applyClients();
bool gHolding;        // a shared request runs: the DSP's and the WPSS's events wait in gHeld, so no vote of theirs starts inside one of ours
uint32_t gHeld;
void service(uint32_t bits) {
    if (gHolding) {gHeld |= bits & ~(kEvAop | kEvRsc); bits &= kEvAop;}
    if (bits & kEvAop) qcom_qmp_step(&gQmp);
    if (bits & kEvWpss) asteroids_wpss_service();
    if (gAdspMode >= 2) {
        if (bits & (kEvSmp2p | kEvGlink)) serviceSmp2p();
        if (bits & (kEvGlink | kEvSend)) {applyClients(); serviceDspGlink();}
    }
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
bool gVoteDone;   // the last vote's done bit was seen
int voteResources(const QcomRpmhResource &ra, const QcomRpmhResource &rb, uint32_t va, uint32_t vb, unsigned count = 2) {
    if (!gRscIrqBits) {
        gRscIrqBits = 1u << kTcs;
        wr(gRsc, kRscTcs + 0, rd(gRsc, kRscTcs + 0) | gRscIrqBits);  // IRQ_ENABLE for our TCS
    }
    const uint32_t addresses[2] = {ra.address, rb.address}, values[2] = {va, vb};
    QcomRpmhWrite writes[16];
    const unsigned n = qcom_rpmh_active_request(&gLayout, kTcs, addresses, values, count, writes, 16);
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
    gVoteDone = (__atomic_load_n(&gRscDone, __ATOMIC_ACQUIRE) & gRscIrqBits) != 0;
    const unsigned m = qcom_rpmh_finish(&gLayout, kTcs, writes, 16);
    for (unsigned i = 0; i < m; ++i) wr(gRsc, kRscTcs + writes[i].offset, writes[i].value);
    return 0;
}

// ---- secure world calls ----
struct ScmResult {int64_t x0; uint64_t x1;};
IOLock *gScmLock;   // set when the modem's thread makes secure calls too: one standard call at a time, as Linux's qcom_scm_lock
ScmResult scmCall(uint32_t service, uint32_t command, uint32_t arginfo, uint64_t a, uint64_t b, uint64_t c, uint64_t d) {
    ScmResult result = {-1, 0};
    if (gScmLock) IOLockLock(gScmLock);
    for (unsigned busy = 0; busy < 20; ++busy) {
        uint64_t function = qcom_scm_fn(service, command), session = 0;
        unsigned resumes = 0;
        for (;;) {
            register uint64_t x0 __asm__("x0") = function, x1 __asm__("x1") = arginfo, x2 __asm__("x2") = a, x3 __asm__("x3") = b,
                              x4 __asm__("x4") = c, x5 __asm__("x5") = d, x6 __asm__("x6") = session, x7 __asm__("x7") = 0;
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
    if (gScmLock) IOLockUnlock(gScmLock);
    return result;
}
ScmResult scm(uint32_t command, uint32_t arginfo, uint64_t a, uint64_t b, uint64_t c) {
    const ScmResult result = scmCall(QCOM_SCM_SVC_PIL, command, arginfo, a, b, c, 0);
    amethyst_wpss_remote_stats[8] = (int32_t)result.x0;
    amethyst_wpss_remote_stats[9] = (int32_t)result.x1;
    if (gAdspMode) {native_adsp_stats[13] = (int32_t)result.x0; native_adsp_stats[14] = (int32_t)result.x1;}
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

// ---- the audio DSP (asteroids AdspProbe.cpp's DSP half; amethyst carve-outs) ----
bool lockedAlloc(const QcomSmemPartition &part, uint16_t id, uint32_t size) {
    if (!lockSmem()) return false;
    const int rc = qcom_smem_alloc(&gSmem, &part, id, size);
    unlockSmem();
    return rc == 0 || rc == QcomSmemExists;
}
volatile uint8_t *dspItem(uint16_t id, uint32_t *size) {
    uint32_t at = 0, bytes = 0;
    if (qcom_smem_find(&gSmem, &gPart, id, &at, &bytes)) return nullptr;
    if (size) *size = bytes;
    return gSmemW.va + at;
}
void readCrashReason() {
    QcomSmemPartition part;
    uint32_t at = 0, size = 0;
    const bool shared = !qcom_smem_partition(&gSmem, QCOM_SMEM_HOST_APPS, kRemotePid, &part) &&
                        !qcom_smem_find(&gSmem, &part, kItemCrash, &at, &size) && size;
    if (!shared && (qcom_smem_partition(&gSmem, QCOM_SMEM_HOST_GLOBAL, QCOM_SMEM_HOST_GLOBAL, &part) ||
                    qcom_smem_find(&gSmem, &part, kItemCrash, &at, &size) || !size))
        return;
    char text[80];
    size_t n = 0;
    for (; n < sizeof text - 1 && n < size; ++n) {const char c = (char)gSmemW.va[at + n]; if (!c) break; text[n] = c >= 32 && c < 127 ? c : '.';}
    text[n] = 0;
    if (n) note("crash: ", text);
}
// Reads only: our SMEM partition with the DSP and its items, the DSP's SMP2P bits, the AOSS links, the RSC id, a crash reason, and the
// display's demura block (the ADSP image's last 0xe00000 bytes land in UEFI's Display_Demura region; Android leaves demura off).
void dspSurvey() {
    int32_t bits = 0;
    if (!qcom_smem_partition(&gSmem, QCOM_SMEM_HOST_APPS, kRemotePid, &gPart)) {
        bits |= 1 << 8;
        const uint16_t ids[5] = {kItemIn, kItemOut, kItemGlinkDesc, kItemGlinkTx, kItemGlinkRx};
        for (unsigned i = 0; i < 5; ++i) if (dspItem(ids[i], nullptr)) bits |= 1 << i;
    }
    QcomSmemPartition global;
    if (!qcom_smem_partition(&gSmem, QCOM_SMEM_HOST_GLOBAL, QCOM_SMEM_HOST_GLOBAL, &global)) bits |= 1 << 9;
    native_adsp_stats[4] = bits;
    native_adsp_stats[3] = -1;
    if (volatile uint8_t *in = dspItem(kItemIn, nullptr)) {
        QcomSmp2p view = {};
        view.in = reinterpret_cast<volatile uint32_t *>(in);
        view.local_pid = 0; view.remote_pid = kRemotePid;
        const int index = qcom_smp2p_check_in(view.in, 0, kRemotePid) ? -1 : qcom_smp2p_find_in(&view, "slave-kernel");
        if (index >= 0) native_adsp_stats[3] = (int32_t)qcom_smp2p_in_value(&view, index);
    }
    const uint32_t up = 0xffff;
    native_adsp_stats[5] = (rd(gAoss, 0) == 0x4d41494cu ? 1 : 0) << 12 | (rd(gAoss, 0xc) == up) << 8 | (rd(gAoss, 0x24) == up) << 9 |
                           (rd(gAoss, 0x14) == up) << 10 | (rd(gAoss, 0x2c) == up) << 11;
    native_adsp_stats[6] = (int32_t)rd(gRsc, 0);
    Window mdss = {};
    if (mapWindow(mdss, 0xae00000, 0x20000)) {
        char text[48];
        snprintf(text, sizeof text, "%08x %08x", rd(mdss, 0x15600), rd(mdss, 0x16600));
        note("demura: ", text);
        unmap(mdss);
    }
    readCrashReason();
}

QcomRpmhResource gLcx, gLmx;
int vote(uint32_t lcx, uint32_t lmx) {
    const int rc = voteResources(gLcx, gLmx, lcx, lmx);
    if (!rc) native_adsp_stats[15] = (int32_t)(lcx | lmx << 8);
    return rc;
}

uint32_t gSlave;
bool gHandedOver;
void serviceSmp2p() {
    if (!gP2p.in) {
        if (volatile uint8_t *in = dspItem(kItemIn, nullptr)) gP2p.in = reinterpret_cast<volatile uint32_t *>(in);
        else return;
    }
    uint32_t value = 0, changed = 0;
    if (qcom_smp2p_service(&gP2p, "slave-kernel", &value, &changed)) kickSmp2p();
    gSlave = value;
    native_adsp_stats[3] = (int32_t)value;
    if (changed & value & kFatal) readCrashReason();
    if ((value & kHandover) && !gHandedOver) {
        gHandedOver = true;
        vote(0, 0);  // the DSP holds its own votes now
    }
}

void pumpSends() {
    for (unsigned i = 0; i < gClientCount; ++i) {
        ShengAdspChannel &c = gClients[i];
        if (!c.glink || !c.glink->up) continue;
        for (;;) {
            IOLockLock(gClientLock);
            if (!c.count) {IOLockUnlock(gClientLock); break;}
            Message *m = &c.queue[c.head];
            IOLockUnlock(gClientLock);
            if (qcom_glink_send(&gGlink, c.glink, m->data, m->length) != QcomGlinkOk) break;
            IOLockLock(gClientLock);
            c.head = (c.head + 1) % kQueue;
            c.count--;
            IOLockUnlock(gClientLock);
        }
    }
}
void serviceDspGlink() {
    if (!gGlinkStarted) return;
    if (!gGlink.rx.data) {
        uint32_t size = 0;
        if (volatile uint8_t *rx = dspItem(kItemGlinkRx, &size)) qcom_glink_set_rx(&gGlink, rx, size);
    }
    qcom_glink_poll(&gGlink);
    pumpSends();
    uint32_t up = 0;
    for (unsigned i = 0; i < gClientCount; ++i) if (gClients[i].glink && gClients[i].glink->up) up |= 1u << i;
    native_adsp_stats[9] = (int32_t)gGlink.rx_messages;
    native_adsp_stats[10] = (int32_t)gGlink.tx_messages;
    native_adsp_stats[11] = (int32_t)(up | (uint32_t)gGlink.version_agreed << 14 | (uint32_t)gGlink.broken << 15);
    native_adsp_stats[12] = (int32_t)gGlink.unknown_opens;
    if (gGlink.unknown_opens && strncmp(native_adsp_text, "crash: ", 7)) note("open: ", gGlink.unknown_names);
    if (gGlink.version_agreed && native_adsp_stats[0] >= DsReady && native_adsp_stats[0] < DsGlink) dspStage(DsGlink);
    if (up && native_adsp_stats[0] >= DsGlink) dspStage(DsChannel);
}
void clientState(void *context, QcomGlinkChannel *, int up) {
    ShengAdspChannel *c = static_cast<ShengAdspChannel *>(context);
    if (c->client.state) c->client.state(c->context, up);
}
void clientReceive(void *context, QcomGlinkChannel *, const uint8_t *data, uint32_t length) {
    ShengAdspChannel *c = static_cast<ShengAdspChannel *>(context);
    if (c->client.receive) c->client.receive(c->context, data, length);
}
void applyClients() {
    if (!gGlinkStarted || !gClientLock) return;
    const QcomGlinkClient glue = {clientState, clientReceive};
    IOLockLock(gClientLock);
    for (unsigned i = 0; i < gClientCount; ++i) {
        ShengAdspChannel &c = gClients[i];
        if (!c.glink) c.glink = qcom_glink_channel(&gGlink, c.name, c.intent_size, c.intent_count, c.storage, &glue, &c, c.initiator);
    }
    IOLockUnlock(gClientLock);
}

int openImage(Image &image, const char *path) {
    bzero(&image, sizeof image);
    int rc = sheng_fw_open(path, &image.file, &image.size);
    if (rc) {image.file = nullptr; return rc;}
    rc = qcom_mdt_parse(&image.mdt, image.size, fileRead, image.file);
    if (rc) {release(image); return 1000 - rc;}
    return 0;
}
void shutdownDsp(bool dtb, bool adsp) {
    if (adsp) scm(QCOM_SCM_PAS_SHUTDOWN, qcom_scm_args(1, 0, 0, 0), kPasAdsp, 0, 0);
    if (dtb) scm(QCOM_SCM_PAS_SHUTDOWN, qcom_scm_args(1, 0, 0, 0), kPasDtb, 0, 0);
}
// The microphone codec's rails, for audio/AmethystAudioProbe.cpp (amethyst-audio bit 8), which asks through amethyst_codec_rails(): ldob7 and
// ldob8, high power mode, 1800 mV (their only level, volcano-regulators.dtsi:290-333), on. Voted on this thread, never from inside service().
volatile int32_t gCodecRails;   // 0 not asked, 1 asked, 2 on, negative failed
void codecRails() {
    if (__atomic_load_n(&gCodecRails, __ATOMIC_ACQUIRE) != 1) return;
    QcomRpmhResource a, b;
    int rc = qcom_cmd_db_find(gDb, kCmdDbSize, "ldob7", &a) || qcom_cmd_db_find(gDb, kCmdDbSize, "ldob8", &b) ? -2 : 0;
    static const uint32_t steps[3][2] = {{8, 7}, {0, 1800}, {4, 1}};   // VRM offsets: mode, voltage (mV), enable
    for (unsigned i = 0; i < 3 && !rc; ++i) {
        QcomRpmhResource ra = a, rb = b;
        ra.address += steps[i][0];
        rb.address += steps[i][0];
        __atomic_store_n(&gRscDone, 0, __ATOMIC_RELEASE);
        rc = voteResources(ra, rb, steps[i][1], steps[i][1]);
        if (!rc && !(__atomic_load_n(&gRscDone, __ATOMIC_ACQUIRE) & gRscIrqBits)) rc = -60;
    }
    __atomic_store_n(&gCodecRails, rc ? rc : 2, __ATOMIC_RELEASE);
}

// Called after the IPCC lines, the AOSS link and the command DB are up (the WPSS needs the same three).
bool dspStart() {
    Image *pair = static_cast<Image *>(IOMallocData(2 * sizeof(Image)));
    if (!pair) {dspFail(DsFirmware, -12); return false;}
    Image &dtb = pair[0], &adsp = pair[1];
    auto give = [&](bool ok) {release(dtb); release(adsp); IOFreeData(pair, 2 * sizeof(Image)); return ok;};
    int rc = openImage(dtb, "modem:adsp_dtb");
    if (rc) {note("fw: ", "adsp_dtb"); dspFail(DsFirmware, rc); IOFreeData(pair, 2 * sizeof(Image)); return false;}
    if ((rc = openImage(adsp, "modem:adsp"))) {note("fw: ", "adsp"); dspFail(DsFirmware, rc); return give(false);}
    native_adsp_stats[7] = (int32_t)(adsp.size >> 10);
    dspStage(DsFirmware);
    if (native_adsp_stats[3] > 0) {dspFail(DsFirmware, -114); return give(false);}  // running already: left alone

    if (qcom_smem_partition(&gSmem, QCOM_SMEM_HOST_APPS, kRemotePid, &gPart)) {dspFail(DsSmp2p, -2); return give(false);}
    if (!lockedAlloc(gPart, kItemOut, QCOM_SMP2P_ITEM_BYTES)) {dspFail(DsSmp2p, -16); return give(false);}
    qcom_smp2p_init_out(&gP2p, reinterpret_cast<volatile uint32_t *>(dspItem(kItemOut, nullptr)), 0, kRemotePid);
    gStopEntry = qcom_smp2p_add_entry(&gP2p, "master-kernel");
    // The sensor domain watches whether we are awake (Android: qcom,smp2p-sleepstate, bit 12). Only with the sensors switched on.
    if (uint32_t sensors = 0; amethyst_chosen_u32("amethyst-sensors", &sensors) && sensors) {
        const int awake = qcom_smp2p_add_entry(&gP2p, "sleepstate");
        if (awake >= 0) qcom_smp2p_update(&gP2p, awake, 1u << 12, 1u << 12);
    }
    dspStage(DsSmp2p);
    kickSmp2p();
    dspStage(DsDoorbells);

    if (qcom_qmp_send(&gQmp, "{class: image, res: load_state, name: adsp, val: on}") < 0 ||
        !waitUntil(1000, [] {return qcom_qmp_step(&gQmp) == QcomQmpOpen;})) {
        qcom_qmp_abandon(&gQmp);
        dspFail(DsLoadState, -60);
        return give(false);
    }
    dspStage(DsLoadState);

    uint32_t lcx = 0, lmx = 0;
    if (qcom_cmd_db_find(gDb, kCmdDbSize, "lcx.lvl", &gLcx) || qcom_cmd_db_find(gDb, kCmdDbSize, "lmx.lvl", &gLmx) ||
        qcom_rpmh_level_index(&gLcx, 0xffffffffu, &lcx) || qcom_rpmh_level_index(&gLmx, 0xffffffffu, &lmx)) {
        dspFail(DsRails, -2);
        return give(false);
    }
    if ((rc = vote(lcx, lmx))) {dspFail(DsRails, rc); return give(false);}
    dspStage(DsRails);

    if ((rc = authenticateHeader(dtb, kPasDtb, kDtbBase)) || (rc = loadSegments(dtb, kDtbBase, kDtbSize)) ||
        (rc = scmOk(scm(QCOM_SCM_PAS_AUTH_AND_RESET, qcom_scm_args(1, 0, 0, 0), kPasDtb, 0, 0)) ? 0 : -3)) {
        dspFail(DsDtb, rc); vote(0, 0); return give(false);
    }
    dspStage(DsDtb);
    if ((rc = authenticateHeader(adsp, kPasAdsp, kAdspBase)) || (rc = loadSegments(adsp, kAdspBase, kAdspSize))) {
        dspFail(DsLoaded, rc); shutdownDsp(true, false); vote(0, 0); return give(false);
    }
    dspStage(DsLoaded);
    const uint64_t began = mach_absolute_time();
    if (!scmOk(scm(QCOM_SCM_PAS_AUTH_AND_RESET, qcom_scm_args(1, 0, 0, 0), kPasAdsp, 0, 0))) {
        dspFail(DsStarted, -3); shutdownDsp(true, false); vote(0, 0); return give(false);
    }
    dspStage(DsStarted);
    const bool ready = waitUntil(5000, [] {return (gSlave & (kReady | kFatal)) != 0;});
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time() - began, &ns);
    native_adsp_stats[8] = (int32_t)(ns / 1000000);
    give(true);   // the metadata may go once the images are authenticated
    if (!ready || (gSlave & kFatal)) {
        readCrashReason();
        dspFail(DsReady, ready ? -5 : -60);
        shutdownDsp(true, true);
        if (!gHandedOver) vote(0, 0);
        return false;
    }
    dspStage(DsReady);
    return true;
}
bool dspGlink() {
    uint32_t size = 0;
    if (!lockedAlloc(gPart, kItemGlinkDesc, 32) || !lockedAlloc(gPart, kItemGlinkTx, kGlinkFifo)) {dspFail(DsGlink, -16); return false;}
    volatile uint8_t *desc = dspItem(kItemGlinkDesc, nullptr), *txf = dspItem(kItemGlinkTx, &size);
    if (!desc || !txf) {dspFail(DsGlink, -2); return false;}
    volatile uint32_t *d = reinterpret_cast<volatile uint32_t *>(desc);
    // Descriptor words: our FIFO's tail and head, then the DSP's FIFO's tail and head.
    const QcomGlinkFifo tx = {&d[1], &d[0], txf, size}, rx = {&d[3], &d[2], nullptr, 0};
    qcom_glink_init(&gGlink, tx, rx, kickGlink, nullptr);
    gGlinkStarted = true;
    applyClients();
    serviceDspGlink();
    return true;
}

// ---- requests of other threads (ModemShared.h): one at a time, run between events by this thread, which stays the only owner of the
// AOSS mailbox, TCS 1 and the SMEM allocator. ----
enum {ReqIdle = 0, ReqPosted = 1, ReqRunning = 2, ReqDone = 3};
struct SharedRequest {uint32_t op, client, a, b; const char *x, *y; const QcomSmemPartition *part; int result;} gRequest;
volatile uint32_t gRequestState;
IOLock *gRequestLock;
RailVotes gVotes;       // cx.lvl and mx.lvl have two wishers now: the WPSS (client 0) and the modem
int voteLevels(uint32_t client, const char *a, const char *b, uint32_t level_a, uint32_t level_b) {
    QcomRpmhResource ra, rb;
    uint32_t ia = 0, ib = 0;
    if (!gDb || !gDbRead) return -19;
    if (qcom_cmd_db_find(gDb, kCmdDbSize, a, &ra) || (b && qcom_cmd_db_find(gDb, kCmdDbSize, b, &rb))) return -2;
    if (!b) rb = ra;
    const int64_t top_a = rail_votes_set(&gVotes, a, client, level_a), top_b = b ? rail_votes_set(&gVotes, b, client, level_b) : 0;
    if (top_a < 0 || top_b < 0) return -22;
    if (qcom_rpmh_level_index(&ra, (uint32_t)top_a, &ia) || qcom_rpmh_level_index(&rb, (uint32_t)top_b, &ib)) return -22;
    return voteResources(ra, rb, ia, ib, b ? 2 : 1);
}
void runShared() {
    uint32_t posted = ReqPosted;
    if (!__atomic_compare_exchange_n(&gRequestState, &posted, ReqRunning, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return;
    SharedRequest &r = gRequest;
    gHeld = 0;
    gHolding = true;
    int rc = -22;
    if (r.op == SharedOpRails) {
        rc = voteLevels(r.client, r.x, r.y, r.a, r.b);
        if (!rc && !gVoteDone) rc = -60;
    } else if (r.op == SharedOpBcm) {
        // MM1 with several users: r.client is this one's bit, r.a whether it wants the bus. Only this thread touches the set.
        static uint32_t mm1Users;
        const uint32_t users = r.a ? mm1Users | r.client : mm1Users & ~r.client;
        if (r.client) r.a = users ? 1u << 30 | 1u << 29 | 1u : 1u << 30;   // commit, valid, the enable mask (milos.c); commit alone drops it
        QcomRpmhResource bcm;
        rc = qcom_cmd_db_find(gDb, kCmdDbSize, r.x, &bcm) ? -2 : voteResources(bcm, bcm, r.a, r.a, 1);
        if (!rc && !gVoteDone) rc = -60;
        if (r.client && (!rc || users == (users & mm1Users))) mm1Users = users;    // a failed wish is not kept, a failed drop is
    } else if (r.op == SharedOpAoss) {
        rc = asteroids_remote::qmp(r.x);
    } else if (r.op == SharedOpSmem) {
        rc = asteroids_remote::allocItem(*r.part, (uint16_t)r.a, r.b);
    }
    gHolding = false;
    if (gHeld) wake(gHeld);
    r.result = rc;
    __atomic_store_n(&gRequestState, ReqDone, __ATOMIC_RELEASE);
    thread_wakeup((event_t)&gRequestState);
}
int sharedCall(const SharedRequest &request) {
    if (amethyst_wpss_remote_stats[0] != StRunning || !gRequestLock) return -11;
    IOLockLock(gRequestLock);
    gRequest = request;
    __atomic_store_n(&gRequestState, ReqPosted, __ATOMIC_RELEASE);
    wake(kEvShared);
    int rc = -60;
    for (unsigned waited = 0;; ++waited) {   // the thread needs at most a second for a message and 100 ms for a vote once it has begun
        if (__atomic_load_n(&gRequestState, __ATOMIC_ACQUIRE) == ReqDone) {rc = gRequest.result; break;}
        uint32_t posted = ReqPosted;
        if (waited >= 1500 && __atomic_compare_exchange_n(&gRequestState, &posted, ReqIdle, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) break;
        IOSleep(2);
    }
    __atomic_store_n(&gRequestState, ReqIdle, __ATOMIC_RELEASE);
    IOLockUnlock(gRequestLock);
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
    if (gAdspMode >= 2) {
        wr(gIpcc, QCOM_IPCC_RECV_ENABLE, qcom_ipcc_id(QCOM_IPCC_CLIENT_LPASS, QCOM_IPCC_SIGNAL_SMP2P));
        wr(gIpcc, QCOM_IPCC_RECV_ENABLE, qcom_ipcc_id(QCOM_IPCC_CLIENT_LPASS, QCOM_IPCC_SIGNAL_GLINK_QMP));
    }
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

    if (gAdspMode) {
        dspSurvey();
        dspStage(DsSurveyed);
        if (gAdspMode >= 2 && dspStart()) dspGlink();
    }
    codecRails();
    asteroids_wpss_run();  // WpssProbe.cpp: with wifi=2 or more, the WPSS and its GLINK edge; returns at once without it
    stage(StRunning);
    for (;;) {
        bool sends = false;
        for (unsigned i = 0; i < gClientCount; ++i) sends |= gClients[i].count != 0;
        codecRails();
        const bool pending = asteroids_wpss_pending() != 0;
        const uint32_t bits = waitEvents(pending || sends ? 1000 : 3600u * 1000u);
        service(bits | (pending ? kEvWpss : 0) | (sends ? kEvSend : 0));
        if (gRequestLock) runShared();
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
int voteRails(const char *a, const char *b, uint32_t level_a, uint32_t level_b) {return voteLevels(SharedClientWpss, a, b, level_a, level_b);}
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
    PE_parse_boot_argn("wifi", &mode, sizeof mode);
    PE_parse_boot_argn("adsp", &gAdspMode, sizeof gAdspMode);
    const bool shared = (amethyst_modem_wanted && amethyst_modem_wanted()) || (amethyst_video_wanted && amethyst_video_wanted());
    if ((mode < 2 && !gAdspMode && !shared) || amethyst_wpss_remote_stats[0]) return;
    if (shared) {gScmLock = IOLockAlloc(); gRequestLock = gScmLock ? IOLockAlloc() : nullptr;}
    if (gAdspMode >= 2) {
        gClientLock = IOLockAlloc();
        if (!gClientLock) gAdspMode = 1;
        else sheng_qrtr_start();   // the router link registers before the DSP can open it
    }
    stage(-100);   // claimed; the thread writes its own stage
    thread_t thread = nullptr;
    if (kernel_thread_start(remoteThread, nullptr, &thread) != KERN_SUCCESS) {fail(StMapped, -7); return;}
    thread_deallocate(thread);
}

extern "C" int amethyst_codec_rails(void) {
    int32_t none = 0;
    if (__atomic_compare_exchange_n(&gCodecRails, &none, 1, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {wake(kEvSend); return 1;}
    return none;
}

extern "C" ShengAdspChannel *sheng_adsp_channel(const char *name, uint32_t intent_size, uint32_t intent_count, int initiator,
                                                const ShengAdspClient *client, void *context) {
    if (!gClientLock || !name || !client || !intent_size || !intent_count || intent_count > QCOM_GLINK_MAX_LOCAL_INTENTS) return nullptr;
    uint8_t *storage = static_cast<uint8_t *>(IOMallocData((vm_size_t)intent_size * intent_count));
    Message *queue = static_cast<Message *>(IOMallocData(sizeof(Message) * kQueue));
    IOLockLock(gClientLock);
    ShengAdspChannel *c = gClientCount < kClients && storage && queue ? &gClients[gClientCount] : nullptr;
    if (c) {
        bzero(c, sizeof *c);
        strlcpy(c->name, name, sizeof c->name);
        c->intent_size = intent_size; c->intent_count = intent_count; c->initiator = initiator;
        c->client = *client; c->context = context; c->storage = storage; c->queue = queue;
        __atomic_store_n(&gClientCount, gClientCount + 1, __ATOMIC_RELEASE);
    }
    IOLockUnlock(gClientLock);
    if (!c) {
        if (storage) IOFreeData(storage, (vm_size_t)intent_size * intent_count);
        if (queue) IOFreeData(queue, sizeof(Message) * kQueue);
        return nullptr;
    }
    wake(kEvSend);
    return c;
}

extern "C" int sheng_adsp_send(ShengAdspChannel *c, const void *data, uint32_t length) {
    if (!c || !data || !length) return -2;
    if (length > SHENG_ADSP_MAX_MESSAGE) return -1;
    IOLockLock(gClientLock);
    if (c->count == kQueue) {IOLockUnlock(gClientLock); return -1;}
    Message &m = c->queue[(c->head + c->count) % kQueue];
    memcpy(m.data, data, length);
    m.length = length;
    c->count++;
    IOLockUnlock(gClientLock);
    wake(kEvSend);
    return 0;
}

// ---- ModemShared.h ----
extern "C" int amethyst_shared_ready(void) {
    const int at = amethyst_wpss_remote_stats[0];
    return at == StRunning && gRequestLock ? 1 : at < 0 && at != -100 ? -1 : 0;
}
extern "C" int amethyst_shared_rails(uint32_t client, const char *a, uint32_t level_a, const char *b, uint32_t level_b) {
    if (!a || client == SharedClientWpss || client >= RAIL_CLIENTS) return -22;
    SharedRequest r = {}; r.op = SharedOpRails; r.client = client; r.x = a; r.y = b; r.a = level_a; r.b = level_b;
    return sharedCall(r);
}
extern "C" int amethyst_shared_bcm(const char *name, uint32_t value) {
    if (!name) return -22;
    SharedRequest r = {}; r.op = SharedOpBcm; r.x = name; r.a = value;
    return sharedCall(r);
}
extern "C" int amethyst_shared_mm1(uint32_t client, bool on) {
    if (!client || client > 31) return -22;
    SharedRequest r = {}; r.op = SharedOpBcm; r.x = "MM1"; r.client = 1u << client; r.a = on;
    return sharedCall(r);
}
extern "C" int amethyst_shared_aoss(const char *message) {
    if (!message) return -22;
    SharedRequest r = {}; r.op = SharedOpAoss; r.x = message;
    return sharedCall(r);
}
extern "C" int amethyst_shared_smem_alloc(const QcomSmemPartition *part, uint16_t item, uint32_t bytes) {
    if (!part) return -22;
    SharedRequest r = {}; r.op = SharedOpSmem; r.part = part; r.a = item; r.b = bytes;
    return sharedCall(r);
}
extern "C" const QcomSmem *amethyst_shared_smem(void) {return amethyst_shared_ready() == 1 ? &gSmem : nullptr;}
extern "C" void amethyst_shared_ring(uint32_t client, uint32_t signal) {if (amethyst_shared_ready() == 1) ::ring(client, signal);}
extern "C" void amethyst_shared_doorbell(uint32_t client, uint32_t signal, int on) {
    if (amethyst_shared_ready() == 1) wr(gIpcc, on ? QCOM_IPCC_RECV_ENABLE : QCOM_IPCC_RECV_DISABLE, qcom_ipcc_id(client, signal));
}
extern "C" int amethyst_shared_scm(uint32_t service, uint32_t command, uint32_t arginfo, uint64_t a, uint64_t b, uint64_t c, uint64_t d, int64_t *x0,
                                   uint64_t *x1) {
    if (amethyst_shared_ready() != 1) return -11;
    const ScmResult r = scmCall(service, command, arginfo, a, b, c, d);
    if (x0) *x0 = r.x0;
    if (x1) *x1 = r.x1;
    return scmOk(r) ? 0 : -1;
}
