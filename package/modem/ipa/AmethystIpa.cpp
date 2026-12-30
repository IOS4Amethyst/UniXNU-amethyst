// SPDX-License-Identifier: BSD-2-Clause-Patent
// amethyst (SM7635): kernel side of the IPA v5.2 driver. Decisions and register sequences are in IpaCore.c (host-tested); this file maps
// the windows, loads the GSI firmware and carries QMI messages to and from the modem driver. Runs on the phone since 2026-12-30; see ../README.md.
//
// Off without /chosen amethyst-ipa (u32) = N, 1..9 (AmethystIpa.h). The thread then only watches amethyst_modem_state() and does nothing
// else until it is 1. N = 1 reads and logs, nothing more. Clock votes and secure calls go through ModemShared.h; there is no storage call.
#include <IOKit/IOLib.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IORegistryEntry.h>
#include <kern/thread.h>
#include "../../SmmuTableLock.h"
extern "C" {
#include "AmethystModem.h"
#include "ModemShared.h"
#include "QcomRpmh.h"
#include "QcomScm.h"
#include "AmethystIpaFirmware.h"
#include "IpaCore.h"
}

// The [ipa] row (BootLog.c): [0] last step done, [1] error of the next one, [2] limit, [3-5] place, wanted, found; [6] SMMU IDR0, [7] IDR1,
// [8] IDR2, [9] sCR0, [10] bank | slot << 8 | asid << 16, [11] item 497 address, [12] its first word, [13] IP0 address, [14] its unit,
// [15] flavor, [16] SRAM size word, [17] GSI status, [18] channels | events << 8, [19] the modem's SMP2P bits, [20] QMI: subscriber 1,
// INIT_DRIVER 2, uC ready 4, indication 8, configured 16, installed 32, acknowledged 64, [21] rules, [22] packets in, [23] bad, [24] out,
// [25] messages lost or refused, [26-43] the first six discarded frames (aipa::bad_frame), [44] empty ones
extern "C" {volatile int32_t native_ipa_stats[27 + 3 * AipaBadFrames];}

namespace {
constexpr uint64_t kCmdDb = 0x81c60000;   // AmethystWpssRemote.cpp
constexpr uint32_t kCmdDbSize = 0x20000, kSlots = 8, kModemWaitSeconds = 600;
struct Message {uint32_t host, from, length; uint8_t body[AMETHYST_MODEM_MAX_SEND];};
struct State {
    aipa core;
    volatile uint8_t *window[3];
    Message *queue;   // kSlots, then one more that the thread works on
    uint32_t head, count;
    uint32_t node, port, service_up;   // the modem's IPA service, written by the modem's thread
};
State *gS;
IOLock *gLock, *gQueueLock;   // gLock: the core. gQueueLock: queue and service fields; never held around a call into the modem driver
int gBase = -1;
volatile int gState;          // amethyst_ipa_state
volatile uint32_t gModemBits, gLost;
AmethystIpaReceive gReceive;
void *gReceiveContext;

uint32_t limit() {
    uint32_t value = 0;
    IORegistryEntry *entry = IORegistryEntry::fromPath("/chosen", gIODTPlane);
    if (!entry) return 0;
    OSData *data = OSDynamicCast(OSData, entry->getProperty("amethyst-ipa"));
    if (data && data->getLength() == 4) memcpy(&value, data->getBytesNoCopy(), 4);
    entry->release();
    return value > AipaWan ? 0 : value;
}
void barrier() {__asm__ volatile("dsb sy" ::: "memory");}
volatile uint8_t *map(uint64_t pa, uint64_t bytes, IOOptionBits cache) {   // kept for the rest of the boot
    IODeviceMemory *memory = IODeviceMemory::withRange(pa, bytes);
    IOMemoryMap *m = memory ? memory->map(kIOMapAnywhere | cache) : nullptr;
    if (memory) memory->release();
    return m ? reinterpret_cast<volatile uint8_t *>(m->getVirtualAddress()) : nullptr;
}

// ---- the core's callbacks ----
template <typename T> volatile T *at(unsigned w, uint32_t offset) {return reinterpret_cast<volatile T *>(gS->window[w] + offset);}
uint32_t opRead(void *, unsigned w, uint32_t o) {const uint32_t v = *at<uint32_t>(w, o); barrier(); return v;}
void opWrite(void *, unsigned w, uint32_t o, uint32_t v) {barrier(); *at<uint32_t>(w, o) = v; barrier();}
uint64_t opRead64(void *, unsigned w, uint32_t o) {const uint64_t v = *at<uint64_t>(w, o); barrier(); return v;}
void opWrite64(void *, unsigned w, uint32_t o, uint64_t v) {barrier(); *at<uint64_t>(w, o) = v; barrier();}
void opSync(void *, void *start, size_t bytes) {
    uint64_t ctr;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    const uintptr_t line = static_cast<uintptr_t>(4) << ((ctr >> 16) & 15), begin = reinterpret_cast<uintptr_t>(start);
    barrier();
    for (uintptr_t a = begin & ~(line - 1); a < begin + bytes; a += line) __asm__ volatile("dc civac, %0" :: "r"(a) : "memory");
    barrier();
}
void opSleep(void *, unsigned ms) {IOSleep(ms);}
uint32_t opNow(void *) {
    uint64_t ns;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return (uint32_t)(ns / 1000000);
}
int opSend(void *, int host, uint32_t port, const uint8_t *body, uint32_t bytes) {return amethyst_modem_send((uint32_t)gBase + (host ? 1 : 0), gS->node, port, body, bytes);}

// ---- the modem driver's callbacks: its thread, its lock held. Copy and leave. ----
void onService(void *, uint32_t service, uint32_t instance, uint32_t node, uint32_t port, int up) {
    if (!ci_is_modem_service(service, instance)) return;
    IOLockLock(gQueueLock);
    if (up) {gS->node = node; gS->port = port; gS->service_up = 1;}
    else if (gS->port == port) gS->service_up = 0;
    IOLockUnlock(gQueueLock);
}
void onData(void *, uint32_t port, uint32_t node, uint32_t from, const uint8_t *body, uint32_t length) {
    IOLockLock(gQueueLock);
    const uint32_t to = port - (uint32_t)gBase;
    if (gS->service_up && node == gS->node && to < 2 && length <= AMETHYST_MODEM_MAX_SEND && gS->count < kSlots) {
        Message &m = gS->queue[(gS->head + gS->count++) % kSlots];
        m.host = to; m.from = from; m.length = length;
        memcpy(m.body, body, length);
    } else gLost = gLost + 1;
    IOLockUnlock(gQueueLock);
}
void onBits(void *, uint32_t value, uint32_t) {gModemBits = value;}

// ---- steps 1 to 3 ----
int look() {   // reads only
    State &s = *gS;
    volatile uint8_t *smem = nullptr;
    uint64_t pa = 0;
    uint32_t bytes = 0;
    volatile int32_t *v = native_ipa_stats;
    if (!(s.window[AipaWinSmmu] = map(AIPA_SMMU_BASE, AIPA_SMMU_SIZE, kIOMapInhibitCache))) return -12;
    v[9] = (int32_t)opRead(nullptr, AipaWinSmmu, 0);
    const aipa_smmu_io io = {nullptr, [](void *c, uint32_t o) {return opRead(c, AipaWinSmmu, o);}, nullptr};   // the choice writes nothing
    aipa_smmu_domain d;
    const int rc = aipa_smmu_pick(&io, &d);
    v[6] = (int32_t)d.id0; v[7] = (int32_t)d.id1; v[8] = (int32_t)d.id2;
    v[10] = (int32_t)(d.bank | d.slot << 8 | d.asid << 16);
    if (volatile uint8_t *db = map(kCmdDb, kCmdDbSize, kIOMapWriteCombineCache)) {
        if (uint8_t *copy = static_cast<uint8_t *>(IOMallocData(kCmdDbSize))) {
            for (uint32_t i = 0; i < kCmdDbSize; i += 4) {const uint32_t w = *reinterpret_cast<volatile uint32_t *>(db + i); memcpy(copy + i, &w, 4);}
            QcomRpmhResource ip0 = {};
            if (!qcom_cmd_db_find(copy, kCmdDbSize, "IP0", &ip0)) {v[13] = (int32_t)ip0.address; v[14] = ip0.levels[0] | ip0.levels[1] << 16;}
            IOFreeData(copy, kCmdDbSize);
        }
    }
    if (amethyst_modem_ipa_memory(&smem, &pa, &bytes) || bytes < AIPA_SMEM_SIZE) return -2;
    s.core.smem = reinterpret_cast<volatile uint32_t *>(smem);
    s.core.smem_pa = (uint32_t)pa;
    v[11] = (int32_t)pa;
    v[12] = (int32_t)s.core.smem[0];
    return rc;
}
int clock() {
    State &s = *gS;
    if (!native_ipa_stats[13]) return -2;   // this phone's command database has no IP0
    if (const int rc = amethyst_shared_bcm("IP0", AIPA_CLOCK_ON)) return rc;
    s.window[AipaWinReg] = map(AIPA_REG_BASE, AIPA_REG_SIZE + AIPA_SRAM_WINDOW, kIOMapInhibitCache);
    s.window[AipaWinGsi] = map(AIPA_GSI_BASE, AIPA_GSI_SIZE, kIOMapInhibitCache);
    if (!s.window[AipaWinReg] || !s.window[AipaWinGsi]) return -12;
    const int rc = aipa_identify(&s.core);
    native_ipa_stats[15] = (int32_t)s.core.flavor;
    native_ipa_stats[16] = (int32_t)s.core.shared;
    native_ipa_stats[17] = (int32_t)opRead(nullptr, AipaWinGsi, AgStatus);
    native_ipa_stats[18] = (int32_t)((opRead(nullptr, AipaWinGsi, AgChannels) & 255) | (opRead(nullptr, AipaWinGsi, AgEvents) & 255) << 8);
    return rc;
}
int pas(uint32_t command, uint32_t args, uint64_t a = 0, uint64_t b = 0) {return amethyst_shared_scm(QCOM_SCM_SVC_PIL, command, args, AIPA_FW_PAS, a, b, 0, nullptr, nullptr);}
struct Joined {const uint8_t *data; uint64_t size;};
int load(Joined *file, QcomMdtImage *mdt, uint8_t *scratch) {
    const uint64_t size = file->size;
    auto read = [](void *c, uint64_t o, void *to, size_t n) {
        const Joined *f = static_cast<const Joined *>(c);
        if (o > f->size || n > f->size - o) return -1;
        memcpy(to, f->data + o, n);
        return 0;
    };
    if (const int rc = aipa_firmware_stage(mdt, size, read, file, scratch, AIPA_FW_SIZE)) return -100 + rc;
    const uint64_t bytes = qcom_mdt_metadata_size(mdt);
    if (!bytes || bytes > 0x10000) return -7;
    IOBufferMemoryDescriptor *meta = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
        kernel_task, (IOOptionBits)kIODirectionInOut | (IOOptionBits)kIOMemoryPhysicallyContiguous, bytes, 0xfffffffffffff000ull);
    if (!meta) return -12;
    int rc = meta->prepare() == kIOReturnSuccess ? 0 : -12;
    if (!rc) {
        uint8_t *va = static_cast<uint8_t *>(meta->getBytesNoCopy());
        rc = qcom_mdt_metadata(mdt, read, file, va, bytes);
        opSync(nullptr, va, bytes);
        if (!rc) rc = pas(QCOM_SCM_PAS_INIT_IMAGE, qcom_scm_args(2, QCOM_SCM_VAL, QCOM_SCM_RW, 0), meta->getPhysicalSegment(0, nullptr, kIOMemoryMapperNone));
        if (!rc) {
            rc = pas(QCOM_SCM_PAS_MEM_SETUP, qcom_scm_args(3, 0, 0, 0), AIPA_FW_BASE, qcom_mdt_span(mdt));
            volatile uint8_t *to = rc ? nullptr : map(AIPA_FW_BASE, AIPA_FW_SIZE, kIOMapWriteCombineCache);
            if (!rc && !to) rc = -12;
            for (uint32_t i = 0; !rc && i < AIPA_FW_SIZE; i += 4) {uint32_t w; memcpy(&w, scratch + i, 4); *reinterpret_cast<volatile uint32_t *>(to + i) = w;}
            barrier();
            if (!rc) rc = pas(QCOM_SCM_PAS_AUTH_AND_RESET, qcom_scm_args(1, 0, 0, 0));
            if (rc) (void)pas(QCOM_SCM_PAS_SHUTDOWN, qcom_scm_args(1, 0, 0, 0));
        }
        meta->complete();
    }
    meta->release();
    return rc;
}
int firmware() {
    if (opRead(nullptr, AipaWinGsi, AgStatus) & 1) return 0;   // GSI runs already
    // ipa_fws.mdt and ipa_fws.bNN next to modem.mdt in the phone's firmware partition, read by the modem driver.
    constexpr uint32_t kJoined = 0x10000, kHeaders = 512;
    uint8_t *joined = static_cast<uint8_t *>(IOMallocData(kJoined + kHeaders));
    if (!joined) return -12;
    auto piece = [](void *, unsigned index, uint64_t offset, void *to, size_t length) {
        char name[16];
        snprintf(name, sizeof name, "ipa_fws.b%02u", index);
        return amethyst_modem_firmware(name, offset, to, (uint32_t)length);
    };
    Joined file = {joined, 0};
    if (amethyst_modem_firmware("ipa_fws.mdt", 0, joined + kJoined, kHeaders) ||
        aipa_firmware_join(joined + kJoined, kHeaders, piece, nullptr, joined, kJoined, &file.size)) {
        IOFreeData(joined, kJoined + kHeaders);
        return -2;
    }
    QcomMdtImage *mdt = IOMallocType(QcomMdtImage);
    uint8_t *scratch = static_cast<uint8_t *>(IOMallocData(AIPA_FW_SIZE));
    int rc = scratch ? load(&file, mdt, scratch) : -12;
    if (scratch) IOFreeData(scratch, AIPA_FW_SIZE);
    IOFreeType(mdt, QcomMdtImage);
    IOFreeData(joined, kJoined + kHeaders);
    for (unsigned i = 0; !rc && !(opRead(nullptr, AipaWinGsi, AgStatus) & 1); ++i) {
        if (i == 200) rc = AipaTimeout;
        IOSleep(1);
    }
    native_ipa_stats[17] = (int32_t)opRead(nullptr, AipaWinGsi, AgStatus);
    return rc;
}
int arena() {
    // Never released: once the stream is routed the IPA may write to it for the rest of the boot.
    IOBufferMemoryDescriptor *m = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
        kernel_task, (IOOptionBits)kIODirectionInOut | (IOOptionBits)kIOMemoryPhysicallyContiguous, AIPA_DMA_BYTES, 0xffffff000ull);
    if (!m || m->prepare() != kIOReturnSuccess) return -12;
    IOByteCount length = 0;
    gS->core.arena_pa = m->getPhysicalSegment(0, &length, kIOMemoryMapperNone);
    gS->core.arena = static_cast<uint8_t *>(m->getBytesNoCopy());
    return length >= AIPA_DMA_BYTES && gS->core.arena ? 0 : -12;
}

void row() {
    const aipa &c = gS->core;
    volatile int32_t *v = native_ipa_stats;
    v[0] = c.stage; v[1] = c.error;
    for (unsigned i = 0; i < 3; ++i) v[3 + i] = (int32_t)c.detail[i];
    v[19] = (int32_t)gModemBits;
    v[20] = (c.subscriber != 0) | (c.shake.modem_ready != 0) << 1 | (c.shake.uc_ready != 0) << 2 | (c.shake.indication_sent != 0) << 3 |
            (c.configured != 0) << 4 | (c.notified >= 1) << 5 | (c.notified >= 2) << 6;
    v[21] = (int32_t)c.filters.count; v[22] = (int32_t)c.rx_packets; v[23] = (int32_t)c.rx_bad; v[24] = (int32_t)c.tx_head;
    v[25] = (int32_t)(gLost + c.bad_messages);
    for (unsigned i = 0; i < 3 * AipaBadFrames; ++i) v[26 + i] = (int32_t)c.bad_frame[i / 3][i % 3];
    v[26 + 3 * AipaBadFrames] = (int32_t)c.rx_empty;
    gState = c.error ? -1 : c.open ? 1 : 0;
}
bool step(int number, int rc) {
    gS->core.error = rc;
    if (!rc) gS->core.stage = number;
    row();
    return !rc && native_ipa_stats[2] > number;
}
void ipaThread(void *, wait_result_t) {
    State &s = *gS;
    const int last = native_ipa_stats[2];
    for (unsigned i = 0; amethyst_modem_state() == 0 && i < kModemWaitSeconds; ++i) IOSleep(1000);
    if (amethyst_modem_state() != 1) {s.core.error = AipaNotReady; row(); return;}
    if (!step(AipaLook, look())) return;
    const bool more = step(AipaClock, clock());
    if (!more) {(void)amethyst_shared_bcm("IP0", AIPA_CLOCK_OFF); return;}
    const AmethystModemClient client = {nullptr, onService, onData, onBits};
    // The callbacks run inside this call too, before gBase is known: they need it only for data to our ports, which cannot come yet.
    const int base = amethyst_modem_register(&client, nullptr);
    if (base < 0) {step(AipaFirmware, base); return;}
    IOLockLock(gQueueLock); gBase = base; IOLockUnlock(gQueueLock);
    if (step(AipaFirmware, firmware()) && step(AipaFirmware, arena())) {
        {SmmuTableLock table; (void)aipa_start(&s.core, AipaSmmu);}   // touch, sound, Wi-Fi, video, Bluetooth and USB claim slots there too
        if (!s.core.error) (void)aipa_start(&s.core, last);
    }
    row();
    if (!s.core.error && last >= AipaQmi) {
        const int rc = amethyst_modem_publish(CI_IPA_SERVICE, CI_QRTR_INSTANCE(CI_HOST_INSTANCE), (uint32_t)gBase + 1);
        if (rc) {s.core.error = rc; row();}
    }
    Message &work = s.queue[kSlots];
    // The clock stays on from here: the modem uses the IPA by itself. This loop also answers its SMP2P question.
    for (uint32_t answered = 0; amethyst_modem_state() == 1;) {
        const uint32_t want = gModemBits & 1 ? 3 : 0;   // valid | enabled (dataipa ipa.c:7597-7601)
        if (want != answered && !amethyst_modem_ipa_bits(3, want)) answered = want;
        for (;;) {
            IOLockLock(gQueueLock);
            const uint32_t port = s.service_up ? s.port : 0;
            const bool have = s.count != 0;
            if (have) {memcpy(&work, &s.queue[s.head], sizeof work); s.head = (s.head + 1) % kSlots; --s.count;}
            IOLockUnlock(gQueueLock);
            IOLockLock(gLock);
            if (last >= AipaQmi) aipa_modem_port(&s.core, port);
            if (have) (work.host ? aipa_to_host : aipa_from_service)(&s.core, work.from, work.body, work.length);
            else (void)aipa_poll(&s.core, last);
            IOLockUnlock(gLock);
            if (!have) break;
        }
        row();
        IOSleep(s.core.open ? 2 : 50);
    }
    IOLockLock(gLock);
    s.core.open = 0;
    if (!s.core.error) s.core.error = AipaNotReady;
    IOLockUnlock(gLock);
    row();
}
}  // namespace

extern "C" void amethyst_ipa_start(void) {
    static bool started;
    if (started) return;
    const uint32_t last = limit();
    if (!last) return;
    started = true;
    gLock = IOLockAlloc();
    gQueueLock = IOLockAlloc();
    State *s = IOMallocType(State);   // zeroed
    s->queue = static_cast<Message *>(IOMallocData((kSlots + 1) * sizeof(Message)));
    if (!gLock || !gQueueLock || !s->queue) return;
    s->core.ops = {nullptr, opRead, opWrite, opRead64, opWrite64, opSync, opSleep, opNow, opSend};
    s->core.receive = gReceive;
    s->core.receive_context = gReceiveContext;
    __atomic_store_n(&gS, s, __ATOMIC_RELEASE);
    native_ipa_stats[2] = (int32_t)last;
    thread_t thread = nullptr;
    if (kernel_thread_start(ipaThread, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
    else {s->core.error = -12; row();}
}
extern "C" int amethyst_ipa_state(void) {return !native_ipa_stats[2] ? AipaNotReady : gState;}
extern "C" void amethyst_ipa_receiver(AmethystIpaReceive receive, void *context) {
    if (!gS) {gReceive = receive; gReceiveContext = context; return;}
    IOLockLock(gLock);
    gS->core.receive = receive;
    gS->core.receive_context = context;
    IOLockUnlock(gLock);
}
extern "C" int amethyst_ipa_send(uint32_t mux, const uint8_t *ip, uint32_t bytes) {
    if (gState != 1) return AipaNotReady;
    IOLockLock(gLock);
    const int rc = aipa_send(&gS->core, mux, ip, bytes);
    IOLockUnlock(gLock);
    return rc;
}
