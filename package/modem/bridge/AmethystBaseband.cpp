// SPDX-License-Identifier: BSD-2-Clause
// amethyst (SM7635): the CommCenter bridge. The IOKit side of Apple's PCIe baseband (AppleBaseband, AppleBasebandPCIControl and one
// AppleBasebandPCIInterface per channel, with the user-client classes the sandbox knows them by) over the modem driver's QRTR client
// (AmethystModem.h). ABM and BBUpdater talk to these as to an MHI modem; the QMUX channels go to the modem's QMI services over QRTR
// (bb_qmux.h), the sahara channel is answered by a device end that reads and drops the firmware it is offered (bb_sahara.h), and the
// board methods are answered by bb_control.h, the data port naming by bb_data.h.
//
// Ported from UniXNU/QcomBaseband baseband/coachz_baseband.cpp (HoshinoYumeka, BSD-2-Clause) for the Coachz (SC7180) port. Changed
// here: the transport is AmethystModem.h (the fourth client: its own 64 local ports, one thread's callbacks with the modem's lock
// held), the bridge state is guarded by its own lock and the modem is only ever called with it dropped (the callbacks come back in
// on the modem's thread), and what the reference answered that this bridge does not: the baseband activation indication (BSP 0xe2
// ActivationRegister 0xb00c, kActivated) and the SAHARA registers that say the chip is unfused (bb_sahara.h says why). Without
// those CommCenter is expected to stop at its firmware/activation check; that is what the log will show.
//
// Off without /chosen amethyst-baseband (u32) = 1, and the modem driver has to be on (amethyst-modem=14, amethyst-wifi-window=1,
// amethyst-modem-loadstate=1; the radio needs amethyst-modem-radio=1, which the modem driver owns).
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <sys/kernel_types.h>
#include <sys/systm.h>
#include <libkern/c++/OSData.h>
#include <kern/thread_call.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <mach/kmod.h>
#include "../AmethystModem.h"
#include "bb_qmux.h"
#include "bb_sahara.h"
#include "bb_control.h"
#include "bb_channels.h"
#include "bb_data.h"
#include "bb_pdp.h"

extern kmod_info_t g_kernel_kmod_info;
extern "C" {
OSReturn OSKextRegisterBoardClasses(const char *, void (*)(void)) __attribute__((weak_import));
bool amethyst_chosen_u32(const char *name, uint32_t *value) __attribute__((weak_import));
int amethyst_modem_register(const AmethystModemClient *, void *) __attribute__((weak_import));
int amethyst_modem_send(uint32_t from, uint32_t node, uint32_t port, const void *body, uint32_t length) __attribute__((weak_import));
int amethyst_modem_close_port(uint32_t port) __attribute__((weak_import));
int amethyst_modem_state(void) __attribute__((weak_import));
void amethyst_baseband_start(void);
void amethyst_baseband_static_init(void) __asm__("__GLOBAL__sub_I_AmethystBaseband.cpp");
}

// The [bb] row (BootLog.c): [0] switch, [1] state (1 published, negative: -1 no memory, -2 class registration, -3 no resource
// service, -4 no modem in time), [2] QMI services, [3] QMI clients, [4] frames dropped, [5] CTL messages accepted without action,
// [6] private requests answered not supported, [7] SAHARA state, [8] SAHARA images read, [9] board calls, [10] board calls
// unsupported, [11] data port step, [12] endpoints named, [13] published services, [14] private request kinds seen
volatile int32_t native_baseband_stats[16] __attribute__((used));

#define BB_FRAME_MAX (64u * 1024u)       // one read or write: a QMUX frame, a SAHARA packet or a READ_DATA answer
#define BB_QUEUE 1024u                   // frames waiting for ABM per channel (the reference's number: a dropped frame is a lost answer)
#define BB_READS 8u                      // asynchronous reads waiting for a frame, per channel
#define BB_SYNC_READ_SECONDS 30u
#define BB_TRACE_KINDS 512u
#define BB_TRACE_BUDGET 6000u

// Which SAHARA images the device end asks for: SBL1 (Qualcomm image id 0x15) first, as the reference does.
static const uint32_t bb_sahara_images[] = { 0x15 };

namespace {
struct bb_frame { uint32_t len; uint8_t *data; };
struct bb_read { OSAsyncReference64 reference; IOMemoryDescriptor *memory; uint32_t len; void *owner; };
struct bb_channel {
    bb_frame frames[BB_QUEUE];
    uint32_t head, count;
    bb_read reads[BB_READS];
    uint32_t reads_waiting;
    void *owner;
    uint32_t opens, frames_in, frames_out, frames_dropped, bytes_in, bytes_out;
};
// A message for the modem, queued by user threads and sent by the bridge's thread with the lock dropped.
struct bb_tx { uint32_t local_port, node, port, len; uint8_t *data; };
constexpr uint32_t kTxQueue = 64;


static IOLock *bb_lock;
static thread_call_t bb_complete_call;
static struct cbq_bridge bb_qmux;
static struct cbs_device bb_sahara;
static struct cbc_state bb_control;
static bb_channel bb_ch[CBH_PUBLISHED];
static bb_tx bb_txq[kTxQueue];
static uint32_t bb_tx_head, bb_tx_count, bb_tx_dropped;
static uint32_t bb_port_base;          // the bridge's first local port (amethyst_modem_register), set before anything is published
static int bb_published;
static int bb_failed;                  // why the bridge stopped on its way to publishing (negative), 0 none
static uint32_t bb_private_seen[64], bb_private_count, bb_ctl_logged, bb_private_answered;
static uint8_t bb_out[BB_FRAME_MAX];     // answers built under the lock
static struct cbp_client bb_pdp_clients[CBQ_MAX_CLIENTS];
static uint32_t bb_pdp_owners[CBQ_MAX_CLIENTS];
static struct cbd_setup bb_data;
static int bb_data_slot[2] = { -1, -1 };   // DPM and WDA clients the bridge itself holds
static uint32_t bb_endpoint_fixes, bb_pdp_lines;
static uint8_t bb_fix[2048];
static bool bb_boot_image_sent;

static uint32_t bb_now_ms(void)
{
    uint64_t ticks, ns;
    clock_get_uptime(&ticks);
    absolutetime_to_nanoseconds(ticks, &ns);
    return (uint32_t)(ns / 1000000u);
}
static void bb_publish_stats(void)
{
    uint32_t clients = 0, servers = 0;
    for (uint32_t i = 0; i < CBQ_MAX_CLIENTS; i++) clients += bb_qmux.client[i].used;
    for (uint32_t i = 0; i < CBQ_MAX_SERVERS; i++) servers += bb_qmux.server[i].present;
    native_baseband_stats[1] = bb_failed ? bb_failed : bb_published ? 1 : 0;
    native_baseband_stats[2] = (int32_t)servers;
    native_baseband_stats[3] = (int32_t)clients;
    native_baseband_stats[4] = (int32_t)bb_qmux.dropped;
    native_baseband_stats[5] = (int32_t)bb_qmux.ctl_other;
    native_baseband_stats[6] = (int32_t)bb_private_answered;
    native_baseband_stats[7] = (int32_t)bb_sahara.state;
    native_baseband_stats[8] = (int32_t)(bb_sahara.bytes ? bb_sahara.image_index + 1u : 0u);
    native_baseband_stats[9] = (int32_t)bb_control.calls;
    native_baseband_stats[10] = (int32_t)bb_control.unsupported;
    native_baseband_stats[11] = (int32_t)bb_data.step;
    native_baseband_stats[12] = (int32_t)bb_endpoint_fixes;
    native_baseband_stats[13] = bb_published ? (int32_t)(4u + CBH_PUBLISHED) : 0;
    native_baseband_stats[14] = (int32_t)bb_private_count;
}

// ------------------------------------------------------------------ queues (bb_lock held)
static void bb_complete(thread_call_param_t, thread_call_param_t);

static void bb_init(void)
{
    if (bb_lock) return;
    bb_lock = IOLockAlloc();
    bb_complete_call = thread_call_allocate(bb_complete, nullptr);
    cbq_init(&bb_qmux, bb_port_base);
    cbc_init(&bb_control);
    cbs_init(&bb_sahara, bb_sahara_images, sizeof bb_sahara_images / sizeof bb_sahara_images[0], 0x10000);
}

// Probe: QMI header fields of each message (service, type, message, transaction, length, QMI error), never TLV contents, so no APN,
// ICCID, APDU or address reaches the log. UIM and WDS print every message; other services the first 6 of a kind, then each power of
// two. A budget keeps the log ring from filling.
static uint64_t bb_trace_key[BB_TRACE_KINDS];
static uint32_t bb_trace_count[BB_TRACE_KINDS], bb_trace_lines, bb_trace_held;
static void bb_trace(const char *dir, uint32_t channel, uint32_t service, uint32_t cid, const uint8_t *sdu, uint32_t n)
{
    if (!service || n < 7u) return;   // CTL has its own SDU layout and its own lines
    const uint32_t type = sdu[0], txn = cbd_rd16(sdu + 1), message = cbd_rd16(sdu + 3);
    const uint32_t error = type == 2u ? (cbd_sdu_ok(sdu, n) ? cbd_error(sdu, n) : 0xfffeu) : 0u;
    const uint64_t key = 1u + ((uint64_t)((uint32_t)dir[0] << 8 | (uint32_t)dir[4]) << 48 | (uint64_t)service << 40 | (uint64_t)type << 32 |
                               (uint64_t)message << 16 | error);
    uint32_t count = 0;
    for (uint32_t i = 0, at = (uint32_t)(key * 0x9e3779b97f4a7c15ull >> 55) % BB_TRACE_KINDS; i < BB_TRACE_KINDS; i++, at = (at + 1) % BB_TRACE_KINDS) {
        if (bb_trace_key[at] != key && bb_trace_key[at]) continue;
        bb_trace_key[at] = key;
        count = ++bb_trace_count[at];
        break;
    }
    const bool always = service == CBD_SVC_UIM || service == CBD_SVC_WDS;
    if (!always && count > 6u && (count & (count - 1u))) return;
    if (bb_trace_lines >= BB_TRACE_BUDGET) { bb_trace_held++; return; }
    bb_trace_lines++;
    printf("AMETHYST bb qmi: %s ch %u svc 0x%x cid %u type %u msg 0x%x txn %u len %u err 0x%x n %u t %u\n",
           dir, channel, service, cid, type, message, txn, n, error, count, bb_now_ms());
}
static void bb_trace_frame(const char *dir, uint32_t channel, const uint8_t *frame, uint32_t len)
{
    if (len >= CBQ_HDR + 7u && frame[0] == 1u) bb_trace(dir, channel, frame[4], frame[5], frame + CBQ_HDR, len - CBQ_HDR);
}

static void bb_push(uint32_t channel, const uint8_t *data, uint32_t len)
{
    if (channel == CBH_QMUX1 || channel == CBH_QMUX2) bb_trace_frame("to-host", channel == CBH_QMUX1 ? 1u : 2u, data, len);
    bb_channel *c = &bb_ch[channel];
    uint8_t *copy = len && len <= BB_FRAME_MAX ? static_cast<uint8_t *>(IOMallocData(len)) : nullptr;
    if (!copy || c->count == BB_QUEUE) {
        if (copy) IOFreeData(copy, len);
        if (c->frames_dropped < 32u)
            printf("AMETHYST bb: dropped frame for ABM on channel %u (%s, %u queued, %u bytes) svc 0x%x type %u msg 0x%x\n", channel,
                   copy ? "queue full" : "no memory", c->count, len, len > 4 ? data[4] : 0u, len > CBQ_HDR ? data[CBQ_HDR] : 0u,
                   len > CBQ_HDR + 4 ? (uint32_t)(data[CBQ_HDR + 3] | data[CBQ_HDR + 4] << 8) : 0u);
        c->frames_dropped++;
        return;
    }
    memcpy(copy, data, len);
    c->frames[(c->head + c->count++) % BB_QUEUE] = { len, copy };
    c->frames_out++;
    c->bytes_out += len;
    IOLockWakeup(bb_lock, c, false);
    if (c->reads_waiting && bb_complete_call) thread_call_enter(bb_complete_call);
}

static bb_frame bb_pop(uint32_t channel)
{
    bb_channel *c = &bb_ch[channel];
    bb_frame f = { 0, nullptr };
    if (!c->count) return f;
    f = c->frames[c->head];
    c->head = (c->head + 1) % BB_QUEUE;
    c->count--;
    return f;
}

static void bb_flush(uint32_t channel)
{
    for (bb_frame f = bb_pop(channel); f.data; f = bb_pop(channel)) IOFreeData(f.data, f.len);
}

// A QMI message for the modem, queued under the lock and sent by the bridge's thread (bb_lock held).
static void bb_queue_tx(uint32_t local_port, uint32_t node, uint32_t port, const uint8_t *data, uint32_t len)
{
    uint8_t *copy = len ? static_cast<uint8_t *>(IOMallocData(len)) : nullptr;
    if (!copy || bb_tx_count == kTxQueue) {
        if (copy) IOFreeData(copy, len);
        bb_tx_dropped++;
        return;
    }
    memcpy(copy, data, len);
    bb_txq[(bb_tx_head + bb_tx_count++) % kTxQueue] = { local_port, node, port, len, copy };
}

static void bb_sahara_restart(void)
{
    struct cbs_out o;
    bb_flush(CBH_SAHARA);
    cbs_init(&bb_sahara, bb_sahara_images, sizeof bb_sahara_images / sizeof bb_sahara_images[0], 0x10000);
    cbs_start(&bb_sahara, &o);
    for (uint32_t i = 0; i < o.count; i++) bb_push(CBH_SAHARA, o.data[i], o.len[i]);
    printf("AMETHYST bb: sahara hello\n");
}

static void bb_private_note(uint32_t service, uint32_t message)
{
    const uint32_t key = service << 16 | (message & 0xffff);
    for (uint32_t i = 0; i < bb_private_count; i++)
        if (bb_private_seen[i] == key) return;
    if (bb_private_count < 64) bb_private_seen[bb_private_count++] = key;
    printf("AMETHYST bb: private QMI service 0x%x message 0x%x answered not supported\n", service, message);
}

// ------------------------------------------------------------------ data port setup (bb_lock held)
static void bb_data_step(void)
{
    uint8_t sdu[128];
    uint32_t service = 0;
    const uint32_t n = cbd_next(&bb_data, sdu, sizeof sdu, &service);
    if (!n) {
        printf("AMETHYST bb: data port: DPM open %s 0x%x; WDA set data format error 0x%x, link %d, uplink %d, downlink %d (asked %u), %d datagrams, %d bytes\n",
               bb_data.has_dpm ? "error" : "skipped, no service,", bb_data.dpm_error, bb_data.wda_error, (int)bb_data.llp, (int)bb_data.ul_dap,
               (int)bb_data.dl_dap, cbd_daps[bb_data.dap_index], (int)bb_data.dl_datagrams, (int)bb_data.dl_size);
        return;
    }
    int *slot = &bb_data_slot[service == CBD_SVC_DPM ? 0 : 1];
    if (*slot < 0) *slot = cbq_client_alloc(&bb_qmux, CBQ_INTERNAL, service);
    const struct cbq_server *server = cbq_server_find(&bb_qmux, service);
    if (*slot < 0 || !server) {
        printf("AMETHYST bb: data port: no client for service %u\n", service);
        bb_data.step = CBD_DONE;
        return;
    }
    bb_queue_tx(bb_port_base + (uint32_t)*slot, server->node, server->port, sdu, n);
}
static void bb_data_start(void)
{
    if (bb_data.step != CBD_IDLE) return;
    bb_data.has_dpm = cbq_server_find(&bb_qmux, CBD_SVC_DPM) != nullptr;
    bb_data.has_wda = cbq_server_find(&bb_qmux, CBD_SVC_WDA) != nullptr;
    bb_data_step();
}

// WDS is still entirely owned by CommCenter. Observe only wire lifecycle facts, never credentials or addresses.
static uint8_t bb_sim_reads_used;
struct bb_sim_read { uint8_t used, channel, cid; uint16_t txn, file; };
static bb_sim_read bb_sim_reads[8];
static uint32_t bb_sim_next;

static void bb_pdp_note(uint32_t local_port, uint32_t cid, uint32_t channel, const uint8_t *sdu, uint32_t n)
{
    const uint32_t slot = local_port - bb_port_base;
    if (slot >= CBQ_MAX_CLIENTS || !cbd_sdu_ok(sdu, n)) return;
    const uint32_t owner = 1u + cid + (channel << 8);
    if (bb_pdp_owners[slot] != owner) {
        bzero(&bb_pdp_clients[slot], sizeof bb_pdp_clients[slot]);
        bb_pdp_clients[slot].family = 4; // WDS default family, overridden by Set IP Family or Start Network
        bb_pdp_owners[slot] = owner;
    }
    cbp_client &c = bb_pdp_clients[slot];
    if (cbp_observe(&c, sdu, n) && bb_pdp_lines++ < 64)
        printf("AMETHYST pdp: WDS type %u message 0x%x txn %u mux %u family %u active %u error %u address-fields %u\n",
               sdu[0], cbd_rd16(sdu + 3), cbd_rd16(sdu + 1), c.mux, c.family, c.active,
               sdu[0] == 2 ? cbd_error(sdu, n) : 0, c.settings);
}

static void bb_sim_request(const struct cbq_result &r, const uint8_t *sdu)
{
    if (r.service != CBD_SVC_UIM) return;
    const uint32_t file = cbd_uim_read_file(sdu, r.len);
    if (file != CBD_EF_ICCID && file != CBD_EF_IMSI) return;
    // Remembered only so the log can say the card's identifiers were read; the values are never kept or logged here.
    bb_sim_reads[bb_sim_next++ % 8] = { 1, r.channel, r.cid, cbd_rd16(sdu + 1), (uint16_t)file };
    bb_sim_reads_used = 1;
}

// A request for the modem, with the data port named as this modem has it (bb_lock held).
static void bb_to_modem(const struct cbq_result &r, const uint8_t *sdu)
{
    if (r.service == CBD_SVC_WDS) bb_pdp_note(r.local_port, r.cid, r.channel, sdu, r.len);
    bb_sim_request(r, sdu);
    const struct cbd_fix f = cbd_endpoint_fix(r.service, sdu, r.len, bb_fix, sizeof bb_fix);
    if (!f.len) {
        bb_queue_tx(r.local_port, r.node, r.port, sdu, r.len);
        return;
    }
    if (bb_endpoint_fixes++ < 8)
        printf("AMETHYST bb: data port: service %u message 0x%x endpoint %u/%u %s %u/%u\n", r.service, (uint32_t)(sdu[3] | sdu[4] << 8),
               f.before_type, f.before_interface, f.inserted ? "added as" : "now", CBD_EP_EMBEDDED, CBD_EP_INTERFACE);
    bb_queue_tx(r.local_port, r.node, r.port, bb_fix, f.len);
}

// A private request the bridge answers itself: 1 when it did. This bridge implements none of CommCenter's Apple-private services
// (VINYL from the eSIM side, BSP activation): all of them answer QMI_ERR_NOT_SUPPORTED below, which is the honest answer from a
// modem that does not have them. Kept as a hook because the reference answers VINYL here.
static int bb_private_answer(uint32_t, const struct cbq_result &, const uint8_t *)
{
    return 0;
}

// One write from ABM on a channel, after its bytes were copied in (bb_lock held).
static void bb_host_write(uint32_t channel, const uint8_t *data, uint32_t len)
{
    bb_channel *c = &bb_ch[channel];
    c->frames_in++;
    c->bytes_in += len;
    if (channel == CBH_SAHARA) {
        const enum cbs_state before = bb_sahara.state;
        for (uint32_t at = 0; at < len && bb_sahara.state != CBS_FAILED;) {
            struct cbs_out o;
            const uint32_t used = cbs_receive(&bb_sahara, data + at, len - at, &o);
            for (uint32_t i = 0; i < o.count; i++) bb_push(CBH_SAHARA, o.data[i], o.len[i]);
            if (!used) break;
            at += used;
        }
        if (bb_sahara.state != before && bb_sahara.state == CBS_COMMAND)
            printf("AMETHYST bb: sahara command mode\n");
        if (bb_sahara.state != before && (bb_sahara.state == CBS_FINISHED || bb_sahara.state == CBS_FAILED || bb_sahara.state == CBS_WAIT_DONE))
            printf("AMETHYST bb: sahara %s, image %u of %u (id 0x%x), host mode %u status %u, last command %u, %u requests, %llu bytes\n",
                   bb_sahara.state == CBS_FINISHED ? "finished" : bb_sahara.state == CBS_FAILED ? "failed" : "image read",
                   bb_sahara.image_index + 1, bb_sahara.image_count, bb_sahara.images[bb_sahara.image_index], bb_sahara.host_mode,
                   bb_sahara.host_status, bb_sahara.last_command, bb_sahara.requests, bb_sahara.bytes);
        return;
    }
    if (channel != CBH_QMUX1 && channel != CBH_QMUX2) return;   // counted above, nothing behind it yet
    const uint32_t qmux = channel == CBH_QMUX1 ? 0 : 1;
    bb_trace_frame("host", qmux + 1u, data, len);
    const struct cbq_result r = cbq_from_host(&bb_qmux, qmux, data, len, bb_out, sizeof bb_out);
    switch (r.kind) {
    case CBQ_TO_HOST:
        bb_push(channel, bb_out, r.len);
        // The first WDS client ABM takes: set the data port up as ModemManager does before its first bind.
        if (r.service == CBD_SVC_WDS && r.local_port && cbq_rd16(data + CBQ_HDR + 2) == CBQ_CTL_GET_CLIENT_ID) bb_data_start();
        if (bb_qmux.ctl_other != bb_ctl_logged) {
            bb_ctl_logged = bb_qmux.ctl_other;
            printf("AMETHYST bb: CTL message 0x%x accepted without action\n", (uint32_t)(data[CBQ_HDR + 2] | data[CBQ_HDR + 3] << 8));
        }
        break;
    case CBQ_TO_MODEM:
        bb_to_modem(r, data + CBQ_HDR);
        break;
    case CBQ_PRIVATE: {
        const uint8_t *sdu = data + CBQ_HDR;
        if (bb_private_answer(channel, r, sdu)) break;
        bb_private_note(r.service, (uint32_t)(sdu[3] | sdu[4] << 8));
        const uint32_t n = cbq_private_unsupported(sdu, r.service, r.cid, bb_out, sizeof bb_out);
        if (n) { bb_private_answered++; bb_push(channel, bb_out, n); }
        break;
    }
    case CBQ_DROP:
        break;
    }
}

// ------------------------------------------------------------------ asynchronous completions
// IOUserClient::sendAsyncResult64 is a protected static; this never-instantiated subclass only forwards to it.
class AmethystBasebandAsync : public IOUserClient {
public:
    static IOReturn send(OSAsyncReference64 reference, IOReturn result, io_user_reference_t *args, UInt32 count)
    {
        return sendAsyncResult64(reference, result, args, count);
    }
};

static void bb_finish_read(bb_read *read, IOReturn result, const uint8_t *data, uint32_t len)
{
    io_user_reference_t args[1] = { 0 };
    if (data && read->memory) {
        const uint32_t n = len < read->len ? len : read->len;
        args[0] = read->memory->writeBytes(0, data, n);
        if (len > read->len) result = kIOReturnOverrun;
    }
    if (read->memory) {
        read->memory->complete();
        read->memory->release();
        read->memory = nullptr;
    }
    AmethystBasebandAsync::send(read->reference, result, args, 1);
}

static void bb_complete(thread_call_param_t, thread_call_param_t)
{
    for (;;) {
        bb_read read;
        bb_frame frame = { 0, nullptr };
        bool found = false;
        IOLockLock(bb_lock);
        for (uint32_t c = 0; c < CBH_PUBLISHED && !found; c++) {
            bb_channel *ch = &bb_ch[c];
            if (!ch->reads_waiting || !ch->count) continue;
            read = ch->reads[0];
            memmove(&ch->reads[0], &ch->reads[1], (--ch->reads_waiting) * sizeof ch->reads[0]);
            frame = bb_pop(c);
            found = true;
        }
        IOLockUnlock(bb_lock);
        if (!found) return;
        bb_finish_read(&read, kIOReturnSuccess, frame.data, frame.len);
        IOFreeData(frame.data, frame.len);
    }
}

// Every read a client has waiting ends with `result` (close, abort).
static void bb_abort_reads(uint32_t channel, void *owner, IOReturn result)
{
    bb_read ended[BB_READS];
    uint32_t n = 0;
    IOLockLock(bb_lock);
    bb_channel *ch = &bb_ch[channel];
    for (uint32_t i = 0; i < ch->reads_waiting;) {
        if (!owner || ch->reads[i].owner == owner) {
            ended[n++] = ch->reads[i];
            memmove(&ch->reads[i], &ch->reads[i + 1], (--ch->reads_waiting - i) * sizeof ch->reads[0]);
        } else {
            i++;
        }
    }
    IOLockWakeup(bb_lock, ch, false);
    IOLockUnlock(bb_lock);
    for (uint32_t i = 0; i < n; i++) bb_finish_read(&ended[i], result, nullptr, 0);
}

// ------------------------------------------------------------------ user memory
static uint8_t *bb_copy_in(task_t task, mach_vm_address_t address, uint32_t len)
{
    if (!len || len > BB_FRAME_MAX) return nullptr;
    IOMemoryDescriptor *memory = IOMemoryDescriptor::withAddressRange(address, len, kIODirectionOut, task);
    uint8_t *copy = static_cast<uint8_t *>(IOMallocData(len));
    bool ok = memory && copy && memory->prepare() == kIOReturnSuccess;
    if (ok) {
        ok = memory->readBytes(0, copy, len) == len;
        memory->complete();
    }
    OSSafeReleaseNULL(memory);
    if (!ok && copy) {
        IOFreeData(copy, len);
        copy = nullptr;
    }
    return copy;
}

static bool bb_async(IOExternalMethodArguments *args) { return args->asyncWakePort != MACH_PORT_NULL && args->asyncReference; }

static void bb_reply(IOExternalMethodArguments *args, IOReturn result, uint32_t count, uint64_t a = 0, uint64_t b = 0)
{
    io_user_reference_t values[2] = { a, b };
    OSAsyncReference64 reference;
    memset(reference, 0, sizeof reference);
    memcpy(reference, args->asyncReference, sizeof(io_user_reference_t) *
           (args->asyncReferenceCount < kOSAsyncRef64Count ? args->asyncReferenceCount : kOSAsyncRef64Count));
    AmethystBasebandAsync::send(reference, result, values, count);
}

// ------------------------------------------------------------------ AppleBasebandPCIInterface
class AppleBasebandPCIUserClient : public IOUserClient {
    OSDeclareDefaultStructors(AppleBasebandPCIUserClient)
    task_t fTask;
    uint32_t fChannel;
public:
    bool initWithTask(task_t task, void *security, UInt32 type, OSDictionary *properties) override
    {
        fTask = task;
        return IOUserClient::initWithTask(task, security, type, properties);
    }
    void setChannel(uint32_t channel) { fChannel = channel; }
    IOReturn clientClose() override
    {
        closeChannel();
        terminate();
        return kIOReturnSuccess;
    }
    void closeChannel()
    {
        bb_abort_reads(fChannel, this, kIOReturnAborted);
        IOLockLock(bb_lock);
        if (bb_ch[fChannel].owner == this) bb_ch[fChannel].owner = nullptr;
        IOLockUnlock(bb_lock);
    }
    IOReturn write(IOExternalMethodArguments *args);
    IOReturn read(IOExternalMethodArguments *args);
    IOReturn readRegister(IOExternalMethodArguments *args);
    IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args, IOExternalMethodDispatch *, OSObject *, void *) override;
};
OSDefineMetaClassAndStructors(AppleBasebandPCIUserClient, IOUserClient)

IOReturn AppleBasebandPCIUserClient::write(IOExternalMethodArguments *args)
{
    uint8_t *copy = nullptr;
    uint32_t len = 0;
    if (bb_async(args)) {
        if (args->scalarInputCount < 2) return kIOReturnBadArgument;
        len = (uint32_t)args->scalarInput[1];
        copy = bb_copy_in(fTask, args->scalarInput[0], len);
    } else if (args->structureInputDescriptor) {
        IOMemoryDescriptor *memory = args->structureInputDescriptor;
        len = (uint32_t)memory->getLength();
        copy = len && len <= BB_FRAME_MAX ? static_cast<uint8_t *>(IOMallocData(len)) : nullptr;
        bool ok = copy && memory->prepare() == kIOReturnSuccess;
        if (ok) {
            ok = memory->readBytes(0, copy, len) == len;
            memory->complete();
        }
        if (!ok && copy) {
            IOFreeData(copy, len);
            copy = nullptr;
        }
    } else if (args->structureInput && args->structureInputSize) {
        len = args->structureInputSize;
        copy = len <= BB_FRAME_MAX ? static_cast<uint8_t *>(IOMallocData(len)) : nullptr;
        if (copy) memcpy(copy, args->structureInput, len);
    }
    if (!copy) return kIOReturnBadArgument;
    IOLockLock(bb_lock);
    bb_host_write(fChannel, copy, len);
    IOLockUnlock(bb_lock);
    IOFreeData(copy, len);
    if (bb_async(args)) bb_reply(args, kIOReturnSuccess, 1, len);
    return kIOReturnSuccess;
}

IOReturn AppleBasebandPCIUserClient::read(IOExternalMethodArguments *args)
{
    if (bb_async(args)) {
        if (args->scalarInputCount < 2 || !args->scalarInput[1]) return kIOReturnBadArgument;
        bb_read r;
        memset(&r, 0, sizeof r);
        memcpy(r.reference, args->asyncReference, sizeof(io_user_reference_t) *
               (args->asyncReferenceCount < kOSAsyncRef64Count ? args->asyncReferenceCount : kOSAsyncRef64Count));
        r.len = (uint32_t)args->scalarInput[1];
        r.owner = this;
        r.memory = IOMemoryDescriptor::withAddressRange(args->scalarInput[0], r.len, kIODirectionIn, fTask);
        if (!r.memory || r.memory->prepare() != kIOReturnSuccess) {
            OSSafeReleaseNULL(r.memory);
            return kIOReturnVMError;
        }
        IOLockLock(bb_lock);
        bb_channel *ch = &bb_ch[fChannel];
        const bool queued = ch->reads_waiting < BB_READS;
        if (queued) ch->reads[ch->reads_waiting++] = r;
        if (queued && ch->count && bb_complete_call) thread_call_enter(bb_complete_call);
        IOLockUnlock(bb_lock);
        if (!queued) {
            r.memory->complete();
            r.memory->release();
            return kIOReturnNoResources;
        }
        return kIOReturnSuccess;
    }
    // synchronous: the next frame, waiting up to BB_SYNC_READ_SECONDS
    uint64_t deadline = 0;
    clock_interval_to_deadline(BB_SYNC_READ_SECONDS, kSecondScale, &deadline);
    IOLockLock(bb_lock);
    bb_channel *ch = &bb_ch[fChannel];
    int waited = THREAD_AWAKENED;
    while (!ch->count && ch->owner == this && waited == THREAD_AWAKENED)
        waited = IOLockSleepDeadline(bb_lock, ch, deadline, THREAD_INTERRUPTIBLE);
    bb_frame frame = bb_pop(fChannel);
    IOLockUnlock(bb_lock);
    if (!frame.data) return waited == THREAD_TIMED_OUT ? kIOReturnTimeout : kIOReturnAborted;
    IOReturn result = kIOReturnSuccess;
    if (args->structureOutputDescriptor) {
        IOMemoryDescriptor *memory = args->structureOutputDescriptor;
        const uint32_t room = (uint32_t)memory->getLength(), n = frame.len < room ? frame.len : room;
        if (memory->prepare() == kIOReturnSuccess) {
            memory->writeBytes(0, frame.data, n);
            memory->complete();
            args->structureOutputDescriptorSize = n;
        } else {
            result = kIOReturnVMError;
        }
        if (frame.len > room) result = kIOReturnOverrun;
    } else if (args->structureOutput) {
        const uint32_t n = frame.len < args->structureOutputSize ? frame.len : args->structureOutputSize;
        memcpy(args->structureOutput, frame.data, n);
        if (frame.len > args->structureOutputSize) result = kIOReturnOverrun;
        args->structureOutputSize = n;
    } else {
        result = kIOReturnBadArgument;
    }
    IOFreeData(frame.data, frame.len);
    return result;
}

// IOABPClass::readRegister: one scalar, the register, and a structure output of the size asked for. The registers read as zeros
// (bb_sahara.h: this modem's chip id and PK hash are not known; the reference's answers are another family's).
IOReturn AppleBasebandPCIUserClient::readRegister(IOExternalMethodArguments *args)
{
    if (args->scalarInputCount < 1) return kIOReturnBadArgument;
    const uint32_t reg = (uint32_t)args->scalarInput[0];   // pbl
    static uint32_t seen;
    if (reg < 32 && !(__atomic_fetch_or(&seen, 1u << reg, __ATOMIC_RELAXED) & (1u << reg)))
        printf("AMETHYST bb: %s register %u read, %u bytes\n", cbh_published[fChannel], reg,
               args->structureOutputDescriptor ? (uint32_t)args->structureOutputDescriptor->getLength() : args->structureOutputSize);
    if (args->structureOutput && args->structureOutputSize) {
        cbs_read_register(reg, static_cast<uint8_t *>(args->structureOutput), args->structureOutputSize);
        return kIOReturnSuccess;
    }
    if (IOMemoryDescriptor *memory = args->structureOutputDescriptor) {
        const uint32_t size = (uint32_t)memory->getLength();
        if (!size || size > BB_FRAME_MAX) return kIOReturnBadArgument;
        uint8_t *data = static_cast<uint8_t *>(IOMallocData(size));
        if (!data) return kIOReturnNoMemory;
        cbs_read_register(reg, data, size);
        IOReturn result = memory->prepare();
        if (result == kIOReturnSuccess) {
            memory->writeBytes(0, data, size);
            memory->complete();
            args->structureOutputDescriptorSize = size;
        }
        IOFreeData(data, size);
        return result;
    }
    return kIOReturnBadArgument;
}

// Selectors and shapes: bb_channels.h (libIOABP's IOConnectCall* sites).
IOReturn AppleBasebandPCIUserClient::externalMethod(uint32_t selector, IOExternalMethodArguments *args, IOExternalMethodDispatch *,
                                                    OSObject *, void *)
{
    if (!args) return kIOReturnBadArgument;
    switch (selector) {
    case 0: {   // open
        IOLockLock(bb_lock);
        bb_channel *ch = &bb_ch[fChannel];
        const bool free_channel = !ch->owner || ch->owner == this;
        if (free_channel) {
            ch->owner = this;
            if (!ch->opens++) printf("AMETHYST bb: %s opened\n", cbh_published[fChannel]);
            if (fChannel == CBH_SAHARA && bb_boot_image_sent) {
                bb_boot_image_sent = false;
                bb_sahara_restart();
            }
        }
        IOLockUnlock(bb_lock);
        return free_channel ? kIOReturnSuccess : kIOReturnExclusiveAccess;
    }
    case 1:     // close
        closeChannel();
        return kIOReturnSuccess;
    case 2:
        return write(args);
    case 3:
        return read(args);
    case 4:     // sendImage (BHI): the modem is already running; the image is accepted and dropped
        printf("AMETHYST bb: %s sendImage %llu bytes dropped\n", cbh_published[fChannel], args->scalarInputCount > 1 ? args->scalarInput[1] : 0ull);
        IOLockLock(bb_lock);
        if (fChannel == CBH_PBL) bb_boot_image_sent = true;
        IOLockUnlock(bb_lock);
        if (bb_async(args)) bb_reply(args, kIOReturnSuccess, 2, args->scalarInputCount > 1 ? args->scalarInput[1] : 0, 0);
        return kIOReturnSuccess;
    case 5:
        return readRegister(args);
    case 6:     // abort channel: pending reads end
        bb_abort_reads(fChannel, this, kIOReturnAborted);
        if (bb_async(args)) bb_reply(args, kIOReturnSuccess, 0);
        return kIOReturnSuccess;
    case 7:     // start channel
    case 9:     // map shared memory: nothing here reads it
    case 10:    // unmap
    case 12:    // deregister time event
        if (bb_async(args)) bb_reply(args, kIOReturnSuccess, 0);
        return kIOReturnSuccess;
    case 11:    // register time event: none is ever sent
        return kIOReturnSuccess;
    default:    // 8 time sync: no time base behind this channel
        printf("AMETHYST bb: channel %s selector %u unsupported\n", cbh_published[fChannel], selector);
        return kIOReturnUnsupported;
    }
}

class AppleBasebandPCIInterface : public IOService {
    OSDeclareDefaultStructors(AppleBasebandPCIInterface)
    uint32_t fChannel;
public:
    bool setup(uint32_t channel)
    {
        fChannel = channel;
        return setProperty(CBH_PROTOCOL_KEY, cbh_published[channel]);
    }
    // IOABPClass::start_nl puts ABPInterfaceProtocol straight in the IOServiceMatching dictionary. IOKit does not compare a key it does not know: this
    // matchPropertyTable does, and without it every client gets whichever channel comes first.
    bool matchPropertyTable(OSDictionary *table, SInt32 *score) override
    {
        return IOService::matchPropertyTable(table, score) && matchProtocol(table);
    }
    bool matchPropertyTable(OSDictionary *table) override
    {
        return IOService::matchPropertyTable(table) && matchProtocol(table);
    }
    bool matchProtocol(OSDictionary *table) const
    {
        OSString *wanted = OSDynamicCast(OSString, table->getObject(CBH_PROTOCOL_KEY));
        return !wanted || wanted->isEqualTo(cbh_published[fChannel]);
    }
    IOReturn newUserClient(task_t task, void *security, UInt32 type, OSDictionary *properties, IOUserClient **out) override
    {
        if (!out) return kIOReturnBadArgument;
        *out = nullptr;
        static uint32_t seen;
        if (!(__atomic_fetch_or(&seen, 1u << fChannel, __ATOMIC_RELAXED) & (1u << fChannel)))
            printf("AMETHYST bb: first user client on %s\n", cbh_published[fChannel]);
        AppleBasebandPCIUserClient *client = OSTypeAlloc(AppleBasebandPCIUserClient);
        if (!client) return kIOReturnNoMemory;
        client->setChannel(fChannel);
        if (!client->initWithTask(task, security, type, properties) || !client->attach(this)) {
            client->release();
            return kIOReturnError;
        }
        if (!client->start(this)) {
            client->detach(this);
            client->release();
            return kIOReturnError;
        }
        *out = client;
        return kIOReturnSuccess;
    }
    IOReturn newUserClient(task_t task, void *security, UInt32 type, IOUserClient **out) override
    {
        return newUserClient(task, security, type, nullptr, out);
    }
};
OSDefineMetaClassAndStructors(AppleBasebandPCIInterface, IOService)

// ------------------------------------------------------------------ AppleBasebandPCIControl
class AppleBasebandPCIControlUserClient : public IOUserClient {
    OSDeclareDefaultStructors(AppleBasebandPCIControlUserClient)
    OSAsyncReference64 fLogs;
    bool fLogsPending;
public:
    void endLogs()
    {
        if (!fLogsPending) return;
        fLogsPending = false;
        io_user_reference_t none[1] = { 0 };
        AmethystBasebandAsync::send(fLogs, kIOReturnAborted, none, 1);
    }
    IOReturn clientClose() override
    {
        endLogs();
        terminate();
        return kIOReturnSuccess;
    }
    IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args, IOExternalMethodDispatch *, OSObject *, void *) override
    {
        if (!args) return kIOReturnBadArgument;
        switch (selector) {
        case 0:   // open
        case 3:   // logger tune
            return kIOReturnSuccess;
        case 1:   // close
            endLogs();
            return kIOReturnSuccess;
        case 2:   // read logs: there are none; the request waits until close
            if (!bb_async(args) || fLogsPending) return kIOReturnBadArgument;
            memset(fLogs, 0, sizeof fLogs);
            memcpy(fLogs, args->asyncReference, sizeof(io_user_reference_t) *
                   (args->asyncReferenceCount < kOSAsyncRef64Count ? args->asyncReferenceCount : kOSAsyncRef64Count));
            fLogsPending = true;
            return kIOReturnSuccess;
        default:
            return kIOReturnUnsupported;
        }
    }
};
OSDefineMetaClassAndStructors(AppleBasebandPCIControlUserClient, IOUserClient)

template <class Client>
static IOReturn bb_open(IOService *service, task_t task, void *security, UInt32 type, OSDictionary *properties, IOUserClient **out)
{
    if (!out) return kIOReturnBadArgument;
    *out = nullptr;
    Client *client = OSTypeAlloc(Client);
    if (!client) return kIOReturnNoMemory;
    if (!client->initWithTask(task, security, type, properties) || !client->attach(service)) {
        client->release();
        return kIOReturnError;
    }
    if (!client->start(service)) {
        client->detach(service);
        client->release();
        return kIOReturnError;
    }
    *out = client;
    return kIOReturnSuccess;
}

class AppleBasebandPCIControl : public IOService {
    OSDeclareDefaultStructors(AppleBasebandPCIControl)
public:
    IOReturn newUserClient(task_t t, void *s, UInt32 type, OSDictionary *p, IOUserClient **out) override
    {
        static uint32_t seen;
        if (!__atomic_exchange_n(&seen, 1, __ATOMIC_RELAXED)) printf("AMETHYST bb: first user client on AppleBasebandPCIControl\n");
        return bb_open<AppleBasebandPCIControlUserClient>(this, t, s, type, p, out);
    }
    IOReturn newUserClient(task_t t, void *s, UInt32 type, IOUserClient **out) override { return newUserClient(t, s, type, nullptr, out); }
};
OSDefineMetaClassAndStructors(AppleBasebandPCIControl, IOService)

// ------------------------------------------------------------------ AppleBaseband
class AppleBasebandUserClient : public IOUserClient {
    OSDeclareDefaultStructors(AppleBasebandUserClient)
public:
    IOReturn clientClose() override
    {
        terminate();
        return kIOReturnSuccess;
    }
    IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args, IOExternalMethodDispatch *, OSObject *, void *) override
    {
        if (!args) return kIOReturnBadArgument;
        uint64_t out[4] = { 0 };
        uint32_t nout = args->scalarOutputCount < 4 ? args->scalarOutputCount : 4;
        IOLockLock(bb_lock);
        const int result = cbc_call(&bb_control, selector, args->scalarInput, args->scalarInputCount, out, &nout);
        // A reset or power-on goes back to before SendImage: nothing greets until the next one.
        if (!result && (selector == CBC_RESET_MODEM || selector == CBC_POWERCYCLE || (selector == CBC_POWER && args->scalarInputCount && args->scalarInput[0]))) {
            bb_boot_image_sent = false;
            bb_flush(CBH_SAHARA);
        }
        IOLockUnlock(bb_lock);
        if (result == CBC_UNSUPPORTED) printf("AMETHYST bb: AppleBaseband selector %u unsupported\n", selector);
        for (uint32_t i = 0; i < nout; i++) args->scalarOutput[i] = out[i];
        args->scalarOutputCount = nout;
        return result;
    }
};
OSDefineMetaClassAndStructors(AppleBasebandUserClient, IOUserClient)

class AppleBaseband : public IOService {
    OSDeclareDefaultStructors(AppleBaseband)
public:
    IOReturn newUserClient(task_t t, void *s, UInt32 type, OSDictionary *p, IOUserClient **out) override
    {
        return bb_open<AppleBasebandUserClient>(this, t, s, type, p, out);
    }
    IOReturn newUserClient(task_t t, void *s, UInt32 type, IOUserClient **out) override { return newUserClient(t, s, type, nullptr, out); }
};
OSDefineMetaClassAndStructors(AppleBaseband, IOService)

// ------------------------------------------------------------------ the data plane's kernel services
// ABM's data::TransportService calls ApplePDPHelperInterface::getInstance()->enableMetadataTrailer() without a null check, and getInstance
// is null without an AppleIPAppender service to open. ApplePDPHelper picks its variant by which PDP manager is registered; this is the Mav
// one. Nothing is behind them until pdp_ip exists: every AppleIPAppender method succeeds with zeroed outputs, and the first use of each
// selector is logged.
class AppleIPAppenderUserClient : public IOUserClient {
    OSDeclareDefaultStructors(AppleIPAppenderUserClient)
public:
    IOReturn clientClose() override
    {
        terminate();
        return kIOReturnSuccess;
    }
    IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args, IOExternalMethodDispatch *, OSObject *, void *) override
    {
        if (!args) return kIOReturnBadArgument;
        static uint32_t seen;
        if (selector < 32 && !(__atomic_fetch_or(&seen, 1u << selector, __ATOMIC_RELAXED) & (1u << selector)))
            printf("AMETHYST bb: AppleIPAppender selector %u answered with zeros\n", selector);
        for (uint32_t i = 0; i < args->scalarOutputCount; i++) args->scalarOutput[i] = 0;
        if (args->structureOutput && args->structureOutputSize) bzero(args->structureOutput, args->structureOutputSize);
        if (args->structureOutputDescriptor) args->structureOutputDescriptorSize = 0;
        return kIOReturnSuccess;
    }
};
OSDefineMetaClassAndStructors(AppleIPAppenderUserClient, IOUserClient)

class AppleIPAppender : public IOService {
    OSDeclareDefaultStructors(AppleIPAppender)
public:
    IOReturn newUserClient(task_t t, void *s, UInt32 type, OSDictionary *p, IOUserClient **out) override
    {
        return bb_open<AppleIPAppenderUserClient>(this, t, s, type, p, out);
    }
    IOReturn newUserClient(task_t t, void *s, UInt32 type, IOUserClient **out) override { return newUserClient(t, s, type, nullptr, out); }
};
OSDefineMetaClassAndStructors(AppleIPAppender, IOService)

// libPCITransport's pci::event::PDPListener matches the base class, ApplePDPHelper the leaf and AppleBasebandPCIPDPManager.
class AppleBasebandPCIPDPManagerBase : public IOService {
    OSDeclareDefaultStructors(AppleBasebandPCIPDPManagerBase)
};
OSDefineMetaClassAndStructors(AppleBasebandPCIPDPManagerBase, IOService)

class AppleBasebandPCIPDPManager : public AppleBasebandPCIPDPManagerBase {
    OSDeclareDefaultStructors(AppleBasebandPCIPDPManager)
};
OSDefineMetaClassAndStructors(AppleBasebandPCIPDPManager, AppleBasebandPCIPDPManagerBase)

class AppleBasebandPCIMAVPDPManager : public AppleBasebandPCIPDPManager {
    OSDeclareDefaultStructors(AppleBasebandPCIMAVPDPManager)
};
OSDefineMetaClassAndStructors(AppleBasebandPCIMAVPDPManager, AppleBasebandPCIPDPManager)

// ------------------------------------------------------------------ publication and the modem driver's entry points
template <class Service>
static Service *bb_publish(IOService *provider, uint32_t channel = ~0u)
{
    Service *service = OSTypeAlloc(Service);
    bool ok = service && service->init();
    if (ok && channel != ~0u) {
        AppleBasebandPCIInterface *interface = OSDynamicCast(AppleBasebandPCIInterface, service);
        ok = interface && interface->setup(channel);
    }
    ok = ok && service->attach(provider);
    if (ok && !service->start(provider)) {
        service->detach(provider);
        ok = false;
    }
    if (!ok) {
        OSSafeReleaseNULL(service);
        return nullptr;
    }
    service->registerService();
    return service;
}

// The modem drivers' callbacks (AmethystModem.h): the modem's thread, its lock held. Copy and leave.
static void onLink(void *, int up)
{
    if (!bb_lock) return;
    IOLockLock(bb_lock);
    if (!up) {
        // The link went down: every service is gone and comes back only after a restart this bridge does not see (one boot).
        for (uint32_t i = 0; i < CBQ_MAX_SERVERS; i++) bb_qmux.server[i].present = 0;
        bzero(bb_pdp_clients, sizeof bb_pdp_clients);
        bb_publish_stats();
    }
    IOLockUnlock(bb_lock);
}
static void onService(void *, uint32_t service, uint32_t instance, uint32_t node, uint32_t port, int up)
{
    if (!bb_lock) return;
    IOLockLock(bb_lock);
    if (up) cbq_server_new(&bb_qmux, service, service | instance << 8, node, port);
    else {
        cbq_server_del(&bb_qmux, service, node, port);
        if (service == CBD_SVC_WDS) bzero(bb_pdp_clients, sizeof bb_pdp_clients);
    }
    bb_publish_stats();
    IOLockUnlock(bb_lock);
}
// QRTR data for one of the bridge's client ports.
static void onData(void *, uint32_t port, uint32_t node, uint32_t from, const uint8_t *body, uint32_t size)
{
    if (!bb_lock) return;
    (void)from;
    IOLockLock(bb_lock);
    if (port < bb_port_base || port >= bb_port_base + CBQ_MAX_CLIENTS) { IOLockUnlock(bb_lock); return; }
    const struct cbq_result r = cbq_from_modem(&bb_qmux, port, node, body, size, bb_out, sizeof bb_out);
    if (r.kind == CBQ_TO_HOST && r.channel == CBQ_INTERNAL) {
        bb_trace("int-rx", 0, r.service, r.cid, body, size);
        if (cbd_answer(&bb_data, r.service, body, size)) bb_data_step();
    } else if (r.kind == CBQ_TO_HOST) {
        if (r.service == CBD_SVC_WDS) bb_pdp_note(port, r.cid, r.channel, body, size);
        bb_push(r.channel == 0 ? CBH_QMUX1 : CBH_QMUX2, bb_out, r.len);
    }
    bb_publish_stats();
    IOLockUnlock(bb_lock);
}

// The bridge's own thread: registers the modem client (the 4th slot; its base is the bridge's local port block), publishes the
// services, then sends what user threads queued for the modem and the DEL_CLIENTs for released QMI clients. The modem is called with
// the bridge's lock dropped (its callbacks come back in on the modem's thread and take it).
static void bbWorker(void *, wait_result_t)
{
    static const AmethystModemClient client = {onLink, onService, onData, nullptr};
    unsigned waited = 0;
    int state;
    while (!(state = amethyst_modem_state ? amethyst_modem_state() : -19) && waited < 600000) { IOSleep(500); waited += 500; }
    if (state != 1) {
        native_baseband_stats[1] = -4;
        return;
    }
    const int base = amethyst_modem_register ? amethyst_modem_register(&client, nullptr) : -19;
    if (base < 0) {
        native_baseband_stats[1] = -2;
        return;
    }
    IOLockLock(bb_lock);
    bb_port_base = (uint32_t)base;
    bb_qmux.port_base = (uint32_t)base;
    IOLockUnlock(bb_lock);
    if (!OSKextRegisterBoardClasses || OSKextRegisterBoardClasses(g_kernel_kmod_info.name, amethyst_baseband_static_init))
        bb_failed = -2;                // the classes were not registered: the modem's services go nowhere, keep sending what was queued
    for (;;) {
        bb_tx batch[16];
        uint32_t n = 0, released[16], r = 0, port;
        IOLockLock(bb_lock);
        while (bb_tx_count && n < 16) {
            batch[n++] = bb_txq[bb_tx_head];
            bb_tx_head = (bb_tx_head + 1) % kTxQueue;
            bb_tx_count--;
        }
        while (r < 16 && (port = cbq_next_release(&bb_qmux))) released[r++] = port;
        bb_publish_stats();
        IOLockUnlock(bb_lock);
        for (uint32_t i = 0; i < n; i++) {
            (void)amethyst_modem_send(batch[i].local_port, batch[i].node, batch[i].port, batch[i].data, batch[i].len);
            IOFreeData(batch[i].data, batch[i].len);
        }
        for (uint32_t i = 0; i < r; i++) (void)(amethyst_modem_close_port ? amethyst_modem_close_port(released[i]) : -19);
        if (!n && !r) IOSleep(10);
    }
}

} // namespace

// Published by the thread below once the modem driver has given the bridge its client. Static init runs under the kext lock.
extern "C" void amethyst_baseband_static_init(void)
{
    IOService *provider = IOService::getResourceService();
    if (!provider) { bb_failed = -3; bb_publish_stats(); return; }
    int made = 0;
    made += provider && bb_publish<AppleBaseband>(provider);
    made += provider && bb_publish<AppleBasebandPCIControl>(provider);
    for (uint32_t c = 0; c < CBH_PUBLISHED; c++) made += provider && bb_publish<AppleBasebandPCIInterface>(provider, c);
    made += provider && bb_publish<AppleBasebandPCIMAVPDPManager>(provider);
    made += provider && bb_publish<AppleIPAppender>(provider);
    bb_published = 1;
    bb_publish_stats();
    printf("AMETHYST bb: %d of %u services published (AppleBaseband, AppleBasebandPCIControl, %u channels, the PDP manager, AppleIPAppender)\n",
           made, 4u + CBH_PUBLISHED, CBH_PUBLISHED);
}

extern "C" void amethyst_baseband_start(void)
{
    static volatile uint32_t once;
    if (__atomic_exchange_n(&once, 1u, __ATOMIC_ACQ_REL)) return;
    uint32_t enabled = 0;
    if (amethyst_chosen_u32 && amethyst_chosen_u32("amethyst-baseband", &enabled)) native_baseband_stats[0] = enabled ? 1 : 0;
    if (enabled != 1) return;
    if (!bb_lock) {
        bb_init();
        if (!bb_lock) { native_baseband_stats[1] = -1; return; }
    }
    if (!amethyst_modem_register) { native_baseband_stats[1] = -2; return; }
    thread_t thread;
    if (kernel_thread_start(bbWorker, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
}
