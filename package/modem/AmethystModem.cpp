// SPDX-License-Identifier: BSD-2-Clause-Patent
// amethyst (SM7635): the modem processor, up to a running IPC router with its EFS, file and locator services, on its own thread. The
// sequence and the services follow marble's MarbleModem.cpp (UniXNU SM7475 port, BSD-2-Clause) and Linux qcom_q6v5_pas.c for the facts; the
// decisions are in ModemCore.c, tested on the host. Shared hardware (IPCC, AOSS, RPMh, SMEM allocation, secure calls) goes through
// ModemShared.h. Runs on the phone since 2026-12-30; see README.md.
//
// Off by default. Device tree /chosen, all u32:
//   amethyst-modem = N            run the steps 1..N of ModemCore.h (enum ModemStage) and stop; absent or 0: this file does nothing
//   amethyst-modem-loadstate = 1  also send the AOSS "load_state" message for the modem (it reset the AOP on SM7475)
//   amethyst-modem-radio = 1      turns the radio on once the modem is stable (step 14); absent: low power, always
//   amethyst-wifi-window = 1      needed too: moves the Wi-Fi DMA window out of the modem's carveout (AsteroidsWifi.cpp)
//
// EFS: the modem gets a RAM copy, made with the storage driver's read-only lookup (native_ufs_nv_find, native_ufs_nv_read). This file has
// no other storage call; without a complete, twice-read copy modem_may_start() stays 0.
#include <IOKit/IOLib.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IORegistryEntry.h>
#include <kern/thread.h>
#include <stddef.h>
extern "C" {
#include "ModemCore.h"
#include "ModemEfs.h"
#include "ModemFiles.h"
#include "ModemLayout.h"
#include "ModemQrtr.h"
#include "ModemRmtfs.h"
#include "ModemShared.h"
#include "ModemTftp.h"
#include "AmethystModem.h"
#include "QcomGlink.h"
#include "QcomMdt.h"
#include "QcomScm.h"
#include "QcomSmem.h"
#include "QcomSmp2p.h"
int native_ufs_part_find(const char *name, uint32_t *lun, uint64_t *first, uint64_t *blocks) __attribute__((weak_import));   // both only read
int native_ufs_part_read(uint32_t lun, uint64_t lba, uint32_t blocks, void *dst) __attribute__((weak_import));
void amethyst_wifi_window(uint64_t *pa, uint64_t *bytes);             // AsteroidsWifi.cpp
int native_ufs_nv_find(const char *name, uint64_t *bytes) __attribute__((weak_import));
int native_ufs_nv_read(int handle, uint64_t offset, void *to, uint32_t bytes) __attribute__((weak_import));
}

// The [modem] row (BootLog.c): [0] stage (ModemCore.h; negative: the step that failed), [1] error, [2] limit, [3] slave-kernel bits,
// [4] doorbells, [5] events: ready 1, handover 2, fatal 4, stopped 8, [6] ms to ready, [7] modem image KiB, [8] metadata bytes, [9] last SCM
// x0, [10] its x1, [11] GLINK in, [12] out, [13] services announced, [14] RMTFS requests, [15] refused, [16] KiB read, [17] KiB written (to
// RAM), [18] TFTP requests, [19] missing files, [20] the EFS partition that failed, [21] DMS mode (-1 unknown), [22] the modem's "ipa" bits,
// [23] packets not sent
extern "C" {volatile int32_t native_modem_stats[24]; char native_modem_text[100];}

namespace {
constexpr uint32_t kEvSmp2p = 1, kEvGlink = 2, kEvSend = 4;
constexpr uint32_t kPortLocator = 2, kPortRmtfs = 3, kPortDms = 4, kPortTftp = 100, kClientPorts = 256;
constexpr uint32_t kIntentBytes = MODEM_QRTR_MAX_PACKET, kIntents = 8, kQueue = 48;
constexpr uint32_t kScmMp = 0x0c, kScmAssign = 0x16, kScmAssignArgs = 0x1117;   // qcom_scm.h; the arguments: 7, pointers read-only
constexpr uint32_t kVmHlos = 3, kVmMss = 15, kReadWrite = 6;

struct Window {IOMemoryMap *map; volatile uint8_t *va;};
struct Packet {uint8_t *data; uint32_t length;};
struct Client {AmethystModemClient call; void *context;};
struct State {
    ModemCore core;
    QcomMdtImage mdt;
    ModemFiles files;
    uint64_t file_bytes;
    ModemEfs efs;
    ModemRmtfs rmtfs;
    ModemTftp tftp;
    ModemQrtr qrtr;
    QcomGlink glink;
    QcomGlinkChannel *ipcrtr;
    QcomSmp2p p2p;
    QcomSmemPartition part;
    Window rmtfs_window;
    uint8_t *intents;
    Packet queue[kQueue];
    uint32_t head, count;
    uint8_t answer[1024];
    uint32_t dms_node, dms_port, dms_transaction;
};
State *gS;                 // heap: the kernel's __DATA is tight
IORecursiveLock *gLock;    // the link: QRTR state, the send queue, the clients
Client gClients[AMETHYST_MODEM_CLIENTS];
uint32_t gClientCount;
volatile uint32_t gPending;
int gStopEntry = -1, gIpaEntry = -1;
uint32_t gIpaSeen;
bool gAssigned, gVoted, gInitialised, gLoadStateSent, gGlinkUp;
volatile bool gIpaWindow, gHold, gLinked, gServed, gEnded;
volatile uint32_t gItemIpa;
volatile uint32_t gLimit = ~0u;
int gRadio;                // /chosen amethyst-modem-radio

uint32_t chosen(const char *name, bool *found = nullptr) {
    uint32_t value = 0;
    IORegistryEntry *entry = IORegistryEntry::fromPath("/chosen", gIODTPlane);
    if (found) *found = entry != nullptr;
    if (!entry) return 0;
    OSData *data = OSDynamicCast(OSData, entry->getProperty(name));
    if (data && data->getLength() == 4) memcpy(&value, data->getBytesNoCopy(), 4);
    entry->release();
    return value;
}
uint32_t limit() {
    if (gLimit != ~0u) return gLimit;
    bool found = false;
    uint32_t value = chosen("amethyst-modem", &found);
    if (value > ModemStable) value = 0;      // not a step: off, not "everything"
    if (found) gLimit = value;               // asked before the device tree plane exists: ask again
    return value;
}
uint32_t nowMs() {
    uint64_t ns;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return (uint32_t)(ns / 1000000);
}
void note(const char *text) {if (text != native_modem_text) strlcpy(native_modem_text, text, sizeof native_modem_text);}
void publishStage() {native_modem_stats[0] = gS->core.stage; native_modem_stats[1] = gS->core.error;}
bool done(int stage) {const bool next = modem_core_done(&gS->core, stage) != 0; publishStage(); return next;}
bool fail(int stage, int error, const char *why) {modem_core_fail(&gS->core, stage, error); publishStage(); note(why); return false;}

bool mapWindow(Window &w, uint64_t pa, uint64_t bytes) {   // write-combined DRAM: aligned stores only (see WpssRemote's regionWrite)
    IODeviceMemory *memory = IODeviceMemory::withRange(pa, bytes);
    w.map = memory ? memory->map(kIOMapAnywhere | kIOMapWriteCombineCache) : nullptr;
    if (memory) memory->release();
    w.va = w.map ? reinterpret_cast<volatile uint8_t *>(w.map->getVirtualAddress()) : nullptr;
    return w.va != nullptr;
}
void unmap(Window &w) {if (w.map) w.map->release(); w = {};}
void barrier() {__asm__ volatile("dsb sy" ::: "memory");}
void store(volatile uint8_t *to, const uint8_t *from, uint64_t n) {   // from null: zeroes
    uint64_t i = 0;
    for (; i < n && (reinterpret_cast<uintptr_t>(to + i) & 7); ++i) to[i] = from ? from[i] : 0;
    for (; n - i >= 8; i += 8) {
        uint64_t v = 0;
        if (from) memcpy(&v, from + i, 8);
        *reinterpret_cast<volatile uint64_t *>(to + i) = v;
    }
    for (; i < n; ++i) to[i] = from ? from[i] : 0;
}
bool patternHolds(uint64_t pa, uint64_t bytes) {
    Window w = {};
    if (!mapWindow(w, pa, bytes)) return false;
    bool ok = true;
    for (uint64_t at = 0; at < bytes; at += 1024) *reinterpret_cast<volatile uint64_t *>(w.va + at) = 0xc3a50f1e00000000ull ^ (pa + at);
    barrier();
    for (uint64_t at = 0; at < bytes; at += 1024) ok &= *reinterpret_cast<volatile uint64_t *>(w.va + at) == (0xc3a50f1e00000000ull ^ (pa + at));
    store(w.va, nullptr, bytes);
    barrier();
    unmap(w);
    return ok;
}

// ---- events ----
void wake(uint32_t bits) {
    __atomic_fetch_or(&gPending, bits, __ATOMIC_RELEASE);
    thread_wakeup((event_t)&gPending);
}
uint32_t waitEvents(uint32_t ms) {
    uint32_t bits = __atomic_exchange_n(&gPending, 0, __ATOMIC_ACQ_REL);
    if (bits) return bits;
    assert_wait_timeout((event_t)&gPending, THREAD_UNINT, ms, kMillisecondScale);
    bits = __atomic_exchange_n(&gPending, 0, __ATOMIC_ACQ_REL);
    if (bits) {clear_wait(current_thread(), THREAD_AWAKENED); return bits;}
    thread_block(THREAD_CONTINUE_NULL);
    return __atomic_exchange_n(&gPending, 0, __ATOMIC_ACQ_REL);
}

// ---- SMEM ----
volatile uint8_t *item(uint16_t id, uint32_t *bytes) {
    const QcomSmem *smem = amethyst_shared_smem();
    uint32_t at = 0, n = 0;
    if (!smem || qcom_smem_find(smem, &gS->part, id, &at, &n)) return nullptr;
    if (bytes) *bytes = n;
    return smem->base + at;
}
void crashReason() {
    uint32_t bytes = 0;
    volatile uint8_t *text = item(MODEM_ITEM_CRASH, &bytes);
    QcomSmemPartition global;
    uint32_t at = 0;
    const QcomSmem *smem = amethyst_shared_smem();
    if ((!text || !bytes) && smem && !qcom_smem_partition(smem, QCOM_SMEM_HOST_GLOBAL, QCOM_SMEM_HOST_GLOBAL, &global) &&
        !qcom_smem_find(smem, &global, MODEM_ITEM_CRASH, &at, &bytes)) text = smem->base + at;
    char line[90] = "crash: ";
    unsigned n = 7;
    for (unsigned i = 0; text && i < bytes && n < sizeof line - 1; ++i) {
        const char c = (char)text[i];
        if (!c) break;
        line[n++] = c >= 32 && c < 127 ? c : '.';
    }
    line[n] = 0;
    note(n > 7 ? line : "fatal bit, no crash text");
}

// ---- secure world ----
int secure(uint32_t service, uint32_t command, uint32_t args, uint64_t a, uint64_t b, uint64_t c, uint64_t d) {
    int64_t x0 = 0;
    uint64_t x1 = 0;
    const int rc = amethyst_shared_scm(service, command, args, a, b, c, d, &x0, &x1);
    native_modem_stats[9] = (int32_t)x0;
    native_modem_stats[10] = (int32_t)x1;
    return rc;
}
// Shares the RMTFS buffer with the modem, or takes it back (msm_sharedmem.c: HLOS and MSS_MSA, read and write).
int assign(bool share) {
    struct Range {uint64_t pa, bytes;};
    struct Permission {uint32_t vm, access; uint64_t context; uint32_t context_bytes, pad;};
    struct Arguments {Range range; uint32_t source[2]; Permission to[2]; uint64_t more[4];} a = {};
    const unsigned from = share ? 1 : 2, to = share ? 2 : 1;
    a.range = {MODEM_RMTFS_PA, MODEM_RMTFS_SIZE};
    a.source[0] = kVmHlos; a.source[1] = kVmMss;
    a.to[0] = {kVmHlos, kReadWrite, 0, 0, 0}; a.to[1] = {kVmMss, kReadWrite, 0, 0, 0};
    a.more[0] = from * sizeof(uint32_t);
    a.more[1] = MODEM_ASSIGN_PA + offsetof(Arguments, to);
    a.more[2] = to * sizeof(Permission);
    Window w = {};
    if (!mapWindow(w, MODEM_ASSIGN_PA, MODEM_ASSIGN_SIZE)) return -12;
    store(w.va, reinterpret_cast<const uint8_t *>(&a), sizeof a);
    barrier();
    const int rc = secure(kScmMp, kScmAssign, kScmAssignArgs, MODEM_ASSIGN_PA, sizeof(Range), MODEM_ASSIGN_PA + offsetof(Arguments, source),
                          MODEM_ASSIGN_PA + offsetof(Arguments, more));
    unmap(w);
    return rc;
}
int pas(uint32_t command) {return secure(QCOM_SCM_SVC_PIL, command, qcom_scm_args(1, 0, 0, 0), MODEM_PAS, 0, 0, 0);}

// ---- EFS copy: read-only source ----
int efsFind(void *, const char *name, uint64_t *bytes) {return native_ufs_nv_find ? native_ufs_nv_find(name, bytes) : -78;}
int efsRead(void *, int handle, uint64_t at, void *to, uint32_t n) {return native_ufs_nv_read ? native_ufs_nv_read(handle, at, to, n) : -78;}
void *efsAllocate(void *, uint32_t n) {return IOMallocData(n);}
void efsRelease(void *, void *p, uint32_t n) {IOFreeData(p, n);}
const ModemEfsSource kEfsSource = {nullptr, efsFind, efsRead, efsAllocate, efsRelease};

// ---- firmware: the phone's own modem partition, read-only (ModemFiles.c looks up "modem_a" and "modem_b" only) ----
int fwFind(const char *name, uint32_t *lun, uint64_t *first, uint64_t *blocks) {
    return native_ufs_part_find ? native_ufs_part_find(name, lun, first, blocks) : 0;
}
int fwRead(uint32_t lun, uint64_t block, uint32_t blocks, void *to) {return native_ufs_part_read ? native_ufs_part_read(lun, block, blocks, to) : 0;}
void *fwAllocate(uint32_t n) {return IOMallocData(n);}
void fwRelease(void *p, uint32_t n) {IOFreeData(p, n);}
const ModemFilesSource kFilesSource = {fwFind, fwRead, fwAllocate, fwRelease};
const uint8_t *tftpFile(void *, const char *name, uint32_t *size) {return modem_files_get(&gS->files, name, size);}

// ---- the router and the services ----
void counters() {
    State &s = *gS;
    native_modem_stats[11] = (int32_t)s.glink.rx_messages; native_modem_stats[12] = (int32_t)s.glink.tx_messages;
    native_modem_stats[13] = (int32_t)s.qrtr.servers;
    native_modem_stats[14] = (int32_t)s.rmtfs.requests; native_modem_stats[15] = (int32_t)s.rmtfs.refused;
    native_modem_stats[16] = (int32_t)(s.rmtfs.read_bytes >> 10); native_modem_stats[17] = (int32_t)(s.rmtfs.written_bytes >> 10);
    native_modem_stats[18] = (int32_t)s.tftp.requests; native_modem_stats[19] = (int32_t)s.tftp.missing;
}
int routerSend(void *, const uint8_t header[QCOM_QRTR_HEADER], const void *body, uint32_t length) {   // gLock held
    State &s = *gS;
    const uint32_t bytes = QCOM_QRTR_HEADER + length;
    uint8_t *copy = s.ipcrtr && s.ipcrtr->up && s.count < kQueue ? static_cast<uint8_t *>(IOMallocData(bytes)) : nullptr;
    if (!copy) {native_modem_stats[23] = native_modem_stats[23] + 1; return -12;}
    memcpy(copy, header, QCOM_QRTR_HEADER);
    if (length) memcpy(copy + QCOM_QRTR_HEADER, body, length);
    s.queue[(s.head + s.count++) % kQueue] = {copy, bytes};
    wake(kEvSend);
    return 0;
}
void dropQueue() {
    State &s = *gS;
    for (; s.count; --s.count, s.head = (s.head + 1) % kQueue) IOFreeData(s.queue[s.head].data, s.queue[s.head].length);
}
void pump() {
    State &s = *gS;
    while (s.count && s.ipcrtr && s.ipcrtr->up) {
        Packet &p = s.queue[s.head];
        const int rc = qcom_glink_send(&s.glink, s.ipcrtr, p.data, p.length);
        if (rc == QcomGlinkAgain) return;
        if (rc != QcomGlinkOk) native_modem_stats[23] = native_modem_stats[23] + 1;
        IOFreeData(p.data, p.length);
        s.head = (s.head + 1) % kQueue;
        --s.count;
    }
}
int tftpSend(void *, uint32_t port, uint32_t node, uint32_t to, const uint8_t *data, uint32_t length) {
    return modem_qrtr_send(&gS->qrtr, port, node, to, data, length);
}
// DMS: reads the operating mode once the service is there and sets the one modem_radio_want asks for: low power, or online with the switch.
void dms(uint16_t message, uint8_t mode) {
    State &s = *gS;
    uint8_t m[11] = {QCOM_QMI_REQUEST, (uint8_t)++s.dms_transaction, 0, (uint8_t)message, 0, 0, 0, 1, 1, 0, mode};
    const uint32_t length = message == 0x2e ? sizeof m : QCOM_QMI_HEADER;
    m[5] = (uint8_t)(length - QCOM_QMI_HEADER);
    if (message != 0x2e || !modem_radio_blocked(2, m, length) || (!mode && !modem_radio_want(&s.core, gRadio, 1))) modem_qrtr_send(&s.qrtr, kPortDms, s.dms_node, s.dms_port, m, length);
}
void dmsAnswer(const uint8_t *body, uint32_t length) {
    QcomQmiMessage m;
    uint32_t n = 0;
    if (qcom_qmi_parse(body, length, &m) || m.type != QCOM_QMI_RESPONSE) return;
    if (m.message == 0x2e) {dms(0x2d, 0); return;}
    const uint8_t *mode = m.message == 0x2d ? qcom_qmi_tlv(&m, 1, &n) : nullptr;
    if (!mode || n != 1) return;
    native_modem_stats[21] = mode[0];
    const int want = modem_radio_want(&gS->core, gRadio, mode[0]);
    if (want >= 0 && gS->dms_transaction < 12) dms(0x2e, (uint8_t)want);
}
const char *const kGps[] = {"gps/gps_service", nullptr};
const QcomPdDomain kDomains[] = {   // as ShengQrtr.c and marble
    {"msm/adsp/audio_pd", 74, nullptr}, {"msm/adsp/root_pd", 74, nullptr}, {"msm/adsp/charger_pd", 74, nullptr},
    {"msm/adsp/sensor_pd", 74, nullptr}, {"msm/cdsp/root_pd", 76, nullptr}, {"msm/modem/root_pd", 180, kGps},
};
void routerData(void *, uint32_t port, uint32_t node, uint32_t from, const uint8_t *body, uint32_t length) {
    State &s = *gS;
    if (port == kPortRmtfs || port == kPortLocator) {
        const uint32_t n = port == kPortRmtfs ? modem_rmtfs_serve(&s.rmtfs, node, body, length, s.answer, sizeof s.answer)
                                              : qcom_servloc_answer(kDomains, sizeof kDomains / sizeof kDomains[0], body, length, s.answer, sizeof s.answer);
        if (n) modem_qrtr_send(&s.qrtr, port, node, from, s.answer, n);
        if (n && s.rmtfs.requests > s.rmtfs.refused) gServed = true;
    } else if (port >= kPortTftp && port <= kPortTftp + MODEM_TFTP_SESSIONS) {
        modem_tftp_receive(&s.tftp, port, node, from, body, length, nowMs());
    } else if (port == kPortDms) {
        dmsAnswer(body, length);
    } else if (port >= kClientPorts && (port - kClientPorts) / AMETHYST_MODEM_PORTS < gClientCount) {
        Client &c = gClients[(port - kClientPorts) / AMETHYST_MODEM_PORTS];
        if (c.call.data) c.call.data(c.context, port, node, from, body, length);
    }
}
void routerService(void *, uint32_t service, uint32_t instance, uint32_t node, uint32_t port, int up) {
    if (service == 2 && up) {gS->dms_node = node; gS->dms_port = port; dms(0x2d, 0);}
    for (uint32_t i = 0; i < gClientCount; ++i)
        if (gClients[i].call.service) gClients[i].call.service(gClients[i].context, service, instance, node, port, up);
}
const ModemQrtrOps kRouter = {nullptr, routerSend, routerData, routerService};
void linkState(void *, QcomGlinkChannel *, int up) {
    if (!up) dropQueue();
    modem_qrtr_link(&gS->qrtr, up);
    gLinked = up != 0;
    for (uint32_t i = 0; i < gClientCount; ++i) if (gClients[i].call.link) gClients[i].call.link(gClients[i].context, up);
}
void linkReceive(void *, QcomGlinkChannel *, const uint8_t *data, uint32_t length) {modem_qrtr_receive(&gS->qrtr, data, length);}
void kickGlink(void *) {amethyst_shared_ring(SHARED_IPCC_MODEM, QCOM_IPCC_SIGNAL_GLINK_QMP);}
void kickSmp2p() {amethyst_shared_ring(SHARED_IPCC_MODEM, QCOM_IPCC_SIGNAL_SMP2P);}

// ---- SMP2P and GLINK service, on this thread with gLock held; returns the state events ----
void dropRails() {
    if (!gVoted) return;
    const int rc = amethyst_shared_rails(SharedClientModem, "cx.lvl", 0, "mss.lvl", 0);
    if (rc) {char t[60]; snprintf(t, sizeof t, "rail votes not dropped: %d", rc); note(t);} else gVoted = false;
}
uint32_t serviceSmp2p() {
    State &s = *gS;
    if (!s.p2p.in) s.p2p.in = reinterpret_cast<volatile uint32_t *>(item(MODEM_ITEM_SMP2P_IN, nullptr));
    if (!s.p2p.in) return 0;
    uint32_t value = 0, changed = 0;
    if (qcom_smp2p_service(&s.p2p, "slave-kernel", &value, &changed)) kickSmp2p();
    native_modem_stats[3] = (int32_t)value;
    if (!qcom_smp2p_check_in(s.p2p.in, 0, MODEM_REMOTE_PID)) {
        const int at = qcom_smp2p_find_in(&s.p2p, "ipa");
        const uint32_t ipa = at >= 0 ? qcom_smp2p_in_value(&s.p2p, at) : gIpaSeen, moved = ipa ^ gIpaSeen;
        gIpaSeen = ipa;
        native_modem_stats[22] = (int32_t)ipa;
        for (uint32_t i = 0; moved && i < gClientCount; ++i) if (gClients[i].call.ipa) gClients[i].call.ipa(gClients[i].context, ipa, moved);
    }
    const uint32_t events = modem_core_slave(&s.core, value);
    native_modem_stats[5] = native_modem_stats[5] | (int32_t)events;
    if (events & ModemEventFatal) crashReason();
    return events;
}
void serviceGlink() {
    State &s = *gS;
    if (!gGlinkUp) return;
    if (!s.glink.rx.data) {
        uint32_t bytes = 0;
        volatile uint8_t *rx = item(MODEM_ITEM_GLINK_RX, &bytes);
        if (rx) qcom_glink_set_rx(&s.glink, rx, bytes);
    }
    qcom_glink_poll(&s.glink);
    pump();
}
uint32_t serviceAll(uint32_t ms) {
    (void)waitEvents(ms);
    IORecursiveLockLock(gLock);
    const uint32_t events = serviceSmp2p();
    if (!(events & ModemEventFatal) && !gS->core.fatal) {serviceGlink(); modem_tftp_poll(&gS->tftp, nowMs());}
    counters();
    IORecursiveLockUnlock(gLock);
    if (events & ModemEventHandover) dropRails();   // the modem holds its own votes now (Linux drops both proxy votes here)
    return events;
}

// ---- the steps ----
bool preflight() {
    State &s = *gS;
    for (unsigned waited = 0; amethyst_shared_ready() == 0; waited += 250) {   // the WPSS start runs first on the owner's thread
        if (waited >= 180000) return fail(ModemPreflight, -60, "shared owner not up");
        IOSleep(250);
    }
    if (amethyst_shared_ready() != 1) return fail(ModemPreflight, -19, "shared owner failed");
    uint64_t pa = 0, bytes = 0;
    amethyst_wifi_window(&pa, &bytes);
    if (pa && modem_owns(pa, bytes)) return fail(ModemPreflight, -16, "wi-fi window in the modem's memory: set amethyst-wifi-window");
    if (qcom_smem_partition(amethyst_shared_smem(), QCOM_SMEM_HOST_APPS, MODEM_REMOTE_PID, &s.part))
        return fail(ModemPreflight, -2, "no smem partition with the modem");
    if (volatile uint8_t *in = item(MODEM_ITEM_SMP2P_IN, nullptr)) {
        QcomSmp2p view = {};
        view.in = reinterpret_cast<volatile uint32_t *>(in);
        view.remote_pid = MODEM_REMOTE_PID;
        const int at = qcom_smp2p_check_in(view.in, 0, MODEM_REMOTE_PID) ? -1 : qcom_smp2p_find_in(&view, "slave-kernel");
        if (at >= 0 && qcom_smp2p_in_value(&view, at)) return fail(ModemPreflight, -114, "the modem runs already");
    }
    if (!patternHolds(MODEM_RMTFS_PA, MODEM_RMTFS_SIZE) || !patternHolds(MODEM_META_PA, MODEM_META_SIZE) ||
        !patternHolds(MODEM_ASSIGN_PA, MODEM_ASSIGN_SIZE)) return fail(ModemPreflight, -5, "low memory does not hold data");
    return done(ModemPreflight);
}
bool firmware() {
    State &s = *gS;
    int rc = modem_files_open(&s.files, &kFilesSource);
    if (rc) return fail(ModemFirmware, rc, "no firmware partition");
    if ((rc = modem_files_image(&s.files, &s.file_bytes))) return fail(ModemFirmware, rc, "no modem image in the partition");
    native_modem_stats[7] = (int32_t)(s.file_bytes >> 10);
    if ((rc = qcom_mdt_parse(&s.mdt, s.file_bytes, modem_files_read, &s.files)) ||
        (rc = modem_image_check(&s.mdt, MODEM_BASE, MODEM_SIZE, MODEM_META_SIZE))) return fail(ModemFirmware, rc, "modem image refused");
    native_modem_stats[8] = (int32_t)qcom_mdt_metadata_size(&s.mdt);
    modem_tftp_init(&s.tftp, kPortTftp, tftpSend, tftpFile, nullptr);
    uint32_t bytes = 0;
    note(tftpFile(nullptr, "modem_pr/mcfg/configs/mcfg_hw/mbn_hw.txt", &bytes) ? "firmware from the modem partition" : "no modem_pr files");
    return done(ModemFirmware);
}
bool efsCopy() {
    uint32_t which = 0;
    const int rc = modem_efs_copy(&gS->efs, &kEfsSource, &which);
    native_modem_stats[20] = rc ? (int32_t)which : -1;
    if (rc) return fail(ModemEfsCopied, rc, "no verified EFS copy: the modem is not started");
    return done(ModemEfsCopied);
}
bool smemItems() {
    State &s = *gS;
    const struct {uint16_t id; uint32_t bytes;} items[] = {{MODEM_ITEM_IPA, MODEM_ITEM_IPA_BYTES}, {MODEM_ITEM_SMP2P_OUT, QCOM_SMP2P_ITEM_BYTES},
        {MODEM_ITEM_GLINK_DESC, 32}, {MODEM_ITEM_GLINK_TX, MODEM_GLINK_FIFO}};
    for (const auto &i : items) {
        const int rc = amethyst_shared_smem_alloc(&s.part, i.id, i.bytes);
        uint32_t bytes = 0;
        volatile uint8_t *at = rc ? nullptr : item(i.id, &bytes);
        if (!at || bytes < i.bytes) return fail(ModemSmem, rc ? rc : -2, "smem item");
        for (uint32_t k = 0; k + 4 <= bytes; k += 4) *reinterpret_cast<volatile uint32_t *>(at + k) = 0;
    }
    qcom_smp2p_init_out(&s.p2p, reinterpret_cast<volatile uint32_t *>(item(MODEM_ITEM_SMP2P_OUT, nullptr)), 0, MODEM_REMOTE_PID);
    gStopEntry = qcom_smp2p_add_entry(&s.p2p, "master-kernel");
    gIpaEntry = qcom_smp2p_add_entry(&s.p2p, "ipa");
    uint32_t bytes = 0;
    volatile uint8_t *desc = item(MODEM_ITEM_GLINK_DESC, nullptr), *fifo = item(MODEM_ITEM_GLINK_TX, &bytes);
    volatile uint32_t *d = reinterpret_cast<volatile uint32_t *>(desc);
    s.intents = static_cast<uint8_t *>(IOMallocData(kIntentBytes * kIntents));
    if (gStopEntry < 0 || gIpaEntry < 0 || !s.intents) return fail(ModemSmem, -12, "smp2p entries or memory");
    const QcomGlinkFifo tx = {&d[1], &d[0], fifo, bytes}, rx = {&d[3], &d[2], nullptr, 0};   // our tail and head, then the modem's
    qcom_glink_init(&s.glink, tx, rx, kickGlink, nullptr);
    const QcomGlinkClient client = {linkState, linkReceive};
    s.ipcrtr = qcom_glink_channel(&s.glink, "IPCRTR", kIntentBytes, kIntents, s.intents, &client, nullptr, 0);
    if (!s.ipcrtr) return fail(ModemSmem, -28, "glink channel");
    barrier();
    gItemIpa = 1;
    return done(ModemSmem);
}
bool rmtfsMemory() {
    State &s = *gS;
    if (!mapWindow(s.rmtfs_window, MODEM_RMTFS_PA, MODEM_RMTFS_SIZE)) return fail(ModemRmtfsMemory, -12, "rmtfs mapping");
    store(s.rmtfs_window.va, nullptr, MODEM_RMTFS_SIZE);
    barrier();
    if (modem_rmtfs_init(&s.rmtfs, &s.efs, s.rmtfs_window.va, (uint32_t)MODEM_RMTFS_PA, (uint32_t)MODEM_RMTFS_SIZE, 0))
        return fail(ModemRmtfsMemory, -22, "rmtfs refused the copy");
    if (assign(true)) return fail(ModemRmtfsMemory, -1, "rmtfs assign refused");
    gAssigned = true;
    return done(ModemRmtfsMemory);
}
bool rails() {
    if (chosen("amethyst-modem-loadstate") == 1) {
        const int rc = amethyst_shared_aoss("{class: image, res: load_state, name: modem, val: on}");
        if (rc) return fail(ModemRails, rc, "aoss load_state");
        gLoadStateSent = true;
    }
    gVoted = true;   // also after an error: the vote may have gone through
    const int rc = amethyst_shared_rails(SharedClientModem, "cx.lvl", MODEM_LEVEL_TURBO, "mss.lvl", MODEM_LEVEL_TURBO);
    if (rc) return fail(ModemRails, rc, "cx.lvl/mss.lvl vote");
    return done(ModemRails);
}
bool metadata() {
    State &s = *gS;
    const uint64_t bytes = qcom_mdt_metadata_size(&s.mdt);   // <= MODEM_META_SIZE: modem_image_check
    uint8_t *copy = static_cast<uint8_t *>(IOMallocData((vm_size_t)bytes));
    Window w = {};
    int rc = !copy ? -12 : qcom_mdt_metadata(&s.mdt, modem_files_read, &s.files, copy, bytes) ? -5 : mapWindow(w, MODEM_META_PA, MODEM_META_SIZE) ? 0 : -12;
    if (!rc) {store(w.va, copy, bytes); barrier();}
    unmap(w);
    if (copy) IOFreeData(copy, (vm_size_t)bytes);
    if (rc) return fail(ModemMetadata, rc, "metadata copy");
    gInitialised = true;
    if (secure(QCOM_SCM_SVC_PIL, QCOM_SCM_PAS_INIT_IMAGE, qcom_scm_args(2, QCOM_SCM_VAL, QCOM_SCM_RW, 0), MODEM_PAS, MODEM_META_PA, 0, 0))
        return fail(ModemMetadata, -1, "pas init image refused");
    if (s.mdt.relocatable && secure(QCOM_SCM_SVC_PIL, QCOM_SCM_PAS_MEM_SETUP, qcom_scm_args(3, 0, 0, 0), MODEM_PAS, MODEM_BASE, qcom_mdt_span(&s.mdt), 0))
        return fail(ModemMetadata, -2, "pas memory setup refused");
    return done(ModemMetadata);
}
bool load() {
    State &s = *gS;
    constexpr uint32_t kChunk = 256 * 1024;
    uint8_t *bounce = static_cast<uint8_t *>(IOMallocData(kChunk));
    int rc = bounce ? 0 : -12;
    for (unsigned i = 0; !rc && i < s.mdt.count; ++i) {
        const QcomMdtSegment &g = s.mdt.segment[i];
        uint64_t at = 0;
        if (!g.load) continue;
        if (qcom_mdt_place(&s.mdt, i, MODEM_BASE, MODEM_SIZE, &at)) {rc = -7; break;}
        const uint64_t start = (MODEM_BASE + at) & ~0x3fffull, lead = MODEM_BASE + at - start;
        Window w = {};
        if (!mapWindow(w, start, (lead + g.memory_size + 0x3fff) & ~0x3fffull)) {rc = -12; break;}
        for (uint64_t have = 0; !rc && have < g.file_size;) {
            const uint32_t n = g.file_size - have < kChunk ? (uint32_t)(g.file_size - have) : kChunk;
            if (modem_files_read(&s.files, g.file_offset + have, bounce, n)) {rc = -5; break;}
            store(w.va + lead + have, bounce, n);
            have += n;
        }
        if (!rc) store(w.va + lead + g.file_size, nullptr, g.memory_size - g.file_size);
        barrier();
        unmap(w);
    }
    if (bounce) IOFreeData(bounce, kChunk);
    if (rc) return fail(ModemLoaded, rc, "segments");
    return done(ModemLoaded);
}
bool start() {
    State &s = *gS;
    gIpaWindow = true;
    for (unsigned waited = 0; gHold && waited < 10000; waited += 10) IOSleep(10);
    gIpaWindow = false;
    if (!modem_may_start(&s.core)) return fail(ModemStarted, -1, "not everything is ready");
    __atomic_store_n(&gPending, 0, __ATOMIC_RELEASE);
    amethyst_shared_doorbell(SHARED_IPCC_MODEM, QCOM_IPCC_SIGNAL_SMP2P, 1);
    amethyst_shared_doorbell(SHARED_IPCC_MODEM, QCOM_IPCC_SIGNAL_GLINK_QMP, 1);
    kickSmp2p();
    const uint32_t began = nowMs();
    if (pas(QCOM_SCM_PAS_AUTH_AND_RESET)) return fail(ModemStarted, -3, "authenticate and reset refused");
    done(ModemStarted);
    while (!s.core.ready && !s.core.fatal && nowMs() - began < MODEM_READY_MS) serviceAll(100);
    native_modem_stats[6] = (int32_t)(nowMs() - began);
    if (s.core.fatal) return fail(ModemReady, -5, native_modem_text);
    if (!s.core.ready) return fail(ModemReady, -60, "no ready bit in 5 s");
    done(ModemReady);
    gGlinkUp = s.core.limit >= ModemGlink;
    wake(kEvGlink);
    return true;
}
// Ends the run: asks a running modem to stop, then takes everything back. Whatever is not certain to be the kernel's again stays mapped and
// allocated: the modem never restarts in this boot.
void finish() {
    State &s = *gS;
    gEnded = true;
    IORecursiveLockLock(gLock);
    const bool was = gLinked;
    gGlinkUp = false;
    dropQueue();
    if (was) linkState(nullptr, nullptr, 0);
    IORecursiveLockUnlock(gLock);
    if (s.core.running && !s.core.fatal && gStopEntry >= 0) {
        s.core.stopping = 1;
        if (qcom_smp2p_update(&s.p2p, gStopEntry, 1, 1)) kickSmp2p();
        for (const uint32_t began = nowMs(); s.core.stopping == 1 && nowMs() - began < 5000;) serviceAll(100);
    }
    if (gStopEntry >= 0) {
        amethyst_shared_doorbell(SHARED_IPCC_MODEM, QCOM_IPCC_SIGNAL_SMP2P, 0);
        amethyst_shared_doorbell(SHARED_IPCC_MODEM, QCOM_IPCC_SIGNAL_GLINK_QMP, 0);
    }
    bool off = true;
    if (gInitialised) off = pas(QCOM_SCM_PAS_SHUTDOWN) == 0;
    dropRails();
    if (gLoadStateSent) amethyst_shared_aoss("{class: image, res: load_state, name: modem, val: off}");
    if (off && s.rmtfs_window.map) {store(s.rmtfs_window.va, nullptr, MODEM_RMTFS_SIZE); barrier();}
    if (off && gAssigned && !assign(false)) gAssigned = false;
    if (!gAssigned && s.rmtfs_window.map) {s.rmtfs.efs = nullptr; unmap(s.rmtfs_window);}
    modem_efs_drop(&s.efs, &kEfsSource);
    modem_tftp_reset(&s.tftp);
    IORecursiveLockLock(gLock);   // amethyst_modem_firmware
    modem_files_close(&s.files);
    IORecursiveLockUnlock(gLock);
}
void run() {
    State &s = *gS;
    if (!preflight() || !firmware() || !efsCopy() || !smemItems() || !rmtfsMemory() || !rails() || !metadata() || !load() || !start()) return;
    const uint32_t ready = nowMs();
    for (;;) {
        serviceAll(s.core.stage < ModemStable || s.count ? 250 : 5000);
        if (s.core.fatal) {
            const int at = s.core.stage + 1;
            fail(at > ModemStable ? ModemStable : at, -5, native_modem_text);
            return;
        }
        const uint32_t since = nowMs() - ready;
        const bool more = (uint32_t)s.core.stage < s.core.limit;
        if (more && s.core.stage == ModemReady && s.glink.version_agreed) done(ModemGlink);
        else if (more && s.core.stage == ModemGlink && s.qrtr.hello_received) done(ModemHello);
        else if (more && s.core.stage == ModemHello && gServed) done(ModemServed);
        else if (more && s.core.stage == ModemServed && since >= MODEM_STABLE_MS) {
            done(ModemStable);
            IORecursiveLockLock(gLock);
            if (gRadio == 1 && s.dms_port) dms(0x2d, 0);   // its answer turns the radio on
            IORecursiveLockUnlock(gLock);
        }
        if (modem_core_brief(&s.core) && since >= MODEM_LOOK_MS) return;
    }
}
void modemThread(void *, wait_result_t) {
    thread_set_thread_name(current_thread(), "amethyst-modem");
    run();
    finish();
}
bool prepare() {   // from registration or the start, whichever comes first: both run long before the modem's thread
    static volatile uint32_t claimed;
    if (__atomic_exchange_n(&claimed, 1, __ATOMIC_ACQ_REL)) {
        for (unsigned i = 0; i < 100 && !__atomic_load_n(&gLock, __ATOMIC_ACQUIRE); ++i) IOSleep(1);
        return gLock != nullptr;
    }
    State *s = static_cast<State *>(IOMallocData(sizeof(State)));   // larger than the typed allocator takes
    if (!s) return false;
    bzero(s, sizeof *s);
    modem_core_init(&s->core, limit());
    gRadio = chosen("amethyst-modem-radio") == 1;
    modem_qrtr_init(&s->qrtr, &kRouter);
    modem_qrtr_publish(&s->qrtr, QCOM_SERVLOC_SERVICE, QCOM_SERVLOC_INSTANCE, kPortLocator);
    modem_qrtr_publish(&s->qrtr, MODEM_RMTFS_SERVICE, MODEM_RMTFS_INSTANCE, kPortRmtfs);
    modem_qrtr_publish(&s->qrtr, MODEM_TFTP_SERVICE, MODEM_TFTP_INSTANCE, kPortTftp);
    gS = s;
    native_modem_stats[2] = (int32_t)s->core.limit;
    native_modem_stats[20] = native_modem_stats[21] = -1;
    __atomic_store_n(&gLock, IORecursiveLockAlloc(), __ATOMIC_RELEASE);
    return gLock != nullptr;
}
}  // namespace

// ---- AmethystWpssRemote.cpp's hooks ----
extern "C" int amethyst_modem_wanted(void);
extern "C" void amethyst_modem_doorbell(uint32_t signal);
extern "C" void amethyst_modem_start(void);
extern "C" int amethyst_modem_wanted(void) {return limit() != 0;}
extern "C" void amethyst_modem_doorbell(uint32_t signal) {   // interrupt context
    native_modem_stats[4] = native_modem_stats[4] + 1;
    wake(signal == QCOM_IPCC_SIGNAL_SMP2P ? kEvSmp2p : kEvGlink);
}
// Called once, after amethyst_wpss_remote_start (AmethystTouchSnapshot.cpp).
extern "C" void amethyst_modem_start(void) {
    static bool started;
    if (started || !limit()) return;
    started = true;
    if (!prepare()) return;
    thread_t thread = nullptr;
    if (kernel_thread_start(modemThread, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
    else fail(ModemPreflight, -7, "no thread");
}

// ---- AmethystModem.h ----
extern "C" int amethyst_modem_state(void) {return !limit() ? -19 : gEnded ? -1 : gLinked && gServed ? 1 : 0;}
extern "C" int amethyst_modem_register(const AmethystModemClient *client, void *context) {
    if (!client) return -22;
    if (!limit() || !prepare()) return -19;
    IORecursiveLockLock(gLock);
    int base = -28;
    if (gClientCount < AMETHYST_MODEM_CLIENTS) {
        base = (int)(kClientPorts + gClientCount * AMETHYST_MODEM_PORTS);
        gClients[gClientCount++] = {*client, context};
        if (gLinked && client->link) client->link(context, 1);
        for (uint32_t i = 0; gLinked && client->service && i < gS->qrtr.servers; ++i)
            client->service(context, gS->qrtr.server[i].service, gS->qrtr.server[i].instance, gS->qrtr.server[i].node, gS->qrtr.server[i].port, 1);
        if (gIpaSeen && client->ipa) client->ipa(context, gIpaSeen, gIpaSeen);
    }
    IORecursiveLockUnlock(gLock);
    return base;
}
static bool clientPort(uint32_t port) {return port >= kClientPorts && (port - kClientPorts) / AMETHYST_MODEM_PORTS < gClientCount;}
extern "C" int amethyst_modem_send(uint32_t from, uint32_t node, uint32_t port, const void *body, uint32_t length) {
    if (!limit() || !gLock || !gLinked) return -19;
    if (!clientPort(from) || !body || !length || length > AMETHYST_MODEM_MAX_SEND) return -1;
    IORecursiveLockLock(gLock);
    const uint32_t service = modem_qrtr_service_at(&gS->qrtr, node, port);
    int rc = modem_radio_blocked(service, static_cast<const uint8_t *>(body), length) ? -1 : 0;
    if (!rc && modem_qrtr_send(&gS->qrtr, from, node, port, body, length)) rc = -12;
    IORecursiveLockUnlock(gLock);
    return rc;
}
extern "C" int amethyst_modem_publish(uint32_t service, uint32_t instance, uint32_t port) {
    if (!limit() || !gLock) return -19;
    if (!clientPort(port)) return -1;
    IORecursiveLockLock(gLock);
    const int rc = modem_qrtr_publish(&gS->qrtr, service, instance, port);
    IORecursiveLockUnlock(gLock);
    return rc;
}
extern "C" int amethyst_modem_close_port(uint32_t port) {
    if (!limit() || !gLock || !gLinked) return -19;
    if (!clientPort(port)) return -1;
    IORecursiveLockLock(gLock);
    const int rc = modem_qrtr_close_port(&gS->qrtr, port);
    IORecursiveLockUnlock(gLock);
    return rc;
}
extern "C" int amethyst_modem_firmware(const char *name, uint64_t offset, void *to, uint32_t length) {
    if (!limit() || !gLock || !gLinked || gEnded) return -19;
    if (!name || !to || strncmp(name, "ipa_fws.", 8)) return -1;
    IORecursiveLockLock(gLock);
    uint32_t size = 0;
    const uint8_t *data = modem_files_get(&gS->files, name, &size);
    const bool fits = data && offset <= size && length <= size - offset;
    if (fits) memcpy(to, data + offset, length);
    IORecursiveLockUnlock(gLock);
    return fits ? 0 : -1;
}
extern "C" int amethyst_modem_ipa_bits(uint32_t mask, uint32_t value) {
    if (!limit() || !gLock || gIpaEntry < 0 || gEnded) return -19;
    IORecursiveLockLock(gLock);
    if (qcom_smp2p_update(&gS->p2p, gIpaEntry, mask, value)) kickSmp2p();
    IORecursiveLockUnlock(gLock);
    return 0;
}
extern "C" int amethyst_modem_ipa_memory(volatile uint8_t **va, uint64_t *pa, uint32_t *bytes) {
    if (!limit() || !gItemIpa || !va || !pa || !bytes) return -19;
    volatile uint8_t *at = item(MODEM_ITEM_IPA, bytes);
    if (!at) return -19;
    *va = at;
    *pa = MODEM_SMEM_BASE + (uint64_t)(at - amethyst_shared_smem()->base);
    return 0;
}
extern "C" int amethyst_modem_ipa_window(void) {return gIpaWindow;}
extern "C" void amethyst_modem_hold(int on) {gHold = on != 0;}
