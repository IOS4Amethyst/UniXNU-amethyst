// SPDX-License-Identifier: BSD-2-Clause-Patent
// en8: mobile data as a wired interface (CellNet.h says how and why). iOS's packets come in through cell_output, the modem's through
// cellnet_packet; both only queue, and one thread hands them on. So nothing here runs the network stack with the IPA's lock held.
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <kern/thread.h>
#include <sys/kern_event.h>
#include <sys/kpi_mbuf.h>
#include <sys/socket.h>
#include <sys/sockio.h>
#include <net/ethernet.h>
#include <net/if.h>
#include <net/if_ether.h>
#include <net/if_media.h>
#include <net/if_types.h>
#include <net/kpi_interface.h>
extern "C" {
#include <net/bpf.h>
}
#include "AmethystCellNet.h"
#include "AmethystIpa.h"
#include "CellData.h"
#include "CellNet.h"

extern int cell_kev_post(struct kev_msg *) __asm__("_kev_post_msg");
extern "C" u_int32_t if_set_xflags(ifnet_t, u_int32_t);

// The [net] row: [0] limit in MB, [1] connect (1) or not (0), [2] Wi-Fi joined, [3] link, [4] interface: 1 made, 2 published, negative
// error, [5] DHCP questions, [6] granted, [7] refused, [8] ARP answers, [9] packets out, [10] in, [11] KB used, [12] not for the modem,
// [13] bad ones from it, [14] dropped: queue full, [15] dropped: IPA busy, [16] no buffer, [17] sessions up, [18] sessions failed
extern "C" {volatile int32_t native_net_stats[19] __attribute__((used));}

namespace {
enum {Unit = 8, Queue = 256, SendTries = 200};
IOLock *gNetLock;     // gNet; taken under the IPA's lock, so nothing is called with it held
IOLock *gQueueLock;   // the two lists
cell_net gNet;
ifnet_t gIf;
volatile bool gLinkUp;
mbuf_t gHead[2], gTail[2];   // 0 to the modem, 1 to iOS
uint32_t gLength[2];

void count(unsigned i) {__atomic_fetch_add(&native_net_stats[i], 1, __ATOMIC_RELAXED);}
void row() {   // gNetLock held
    volatile int32_t *v = native_net_stats;
    v[5] = (int32_t)gNet.asked; v[6] = (int32_t)gNet.granted; v[7] = (int32_t)gNet.refused; v[8] = (int32_t)gNet.arp; v[9] = (int32_t)gNet.out;
    v[10] = (int32_t)gNet.in; v[11] = (int32_t)(gNet.used >> 10); v[12] = (int32_t)gNet.bad_out; v[13] = (int32_t)gNet.bad_in;
}
void queue(unsigned way, mbuf_t m) {
    mbuf_setnextpkt(m, nullptr);
    IOLockLock(gQueueLock);
    const bool room = gLength[way] < Queue;
    if (room) {
        if (gTail[way]) mbuf_setnextpkt(gTail[way], m); else gHead[way] = m;
        gTail[way] = m;
        ++gLength[way];
        IOLockWakeup(gQueueLock, &gHead, true);
    }
    IOLockUnlock(gQueueLock);
    if (!room) {mbuf_freem(m); count(14);}
}
// header is the Ethernet header, or null when it is the first 14 bytes of data
mbuf_t frame(const uint8_t *header, const uint8_t *data, size_t bytes) {
    enum : size_t {Align = 2, Cluster = 2048};   // Align puts the IP header on a 4-byte boundary
    const size_t total = bytes + (header ? 14 : 0);
    if (total + Align > Cluster) return nullptr;
    mbuf_t m = nullptr;   // always one cluster: asked for a few hundred bytes, the kernel may give two small buffers (every DHCP answer was lost so)
    if (mbuf_allocpacket(MBUF_DONTWAIT, Cluster, nullptr, &m)) {count(16); return nullptr;}
    if (mbuf_next(m) || mbuf_maxlen(m) < mbuf_leadingspace(m) + Align + total) {mbuf_freem(m); count(16); return nullptr;}
    uint8_t *at = static_cast<uint8_t *>(mbuf_datastart(m)) + mbuf_leadingspace(m) + Align;
    if (mbuf_setdata(m, at, total)) {mbuf_freem(m); count(16); return nullptr;}
    if (header) {memcpy(at, header, 14); at += 14;}
    memcpy(at, data, bytes);
    mbuf_pkthdr_setlen(m, total);
    return m;
}
void toModem(mbuf_t m, uint8_t *buffer) {
    uint8_t reply[CELL_NET_REPLY];
    uint32_t bytes = 0;
    const size_t length = mbuf_pkthdr_len(m);
    const bool whole = length >= 14 && length <= 1600 && !mbuf_copydata(m, 0, length, buffer);
    mbuf_freem(m);
    if (!whole) return;
    IOLockLock(gNetLock);
    const int what = cell_net_output(&gNet, buffer, (uint32_t)length, &bytes, reply);
    row();
    IOLockUnlock(gNetLock);
    if (what == CellNetForward) {
        int rc = -16;
        for (unsigned i = 0; i < SendTries && gLinkUp && (rc = amethyst_ipa_send(DATA_MUX, buffer + 14, bytes)) == -16; ++i) IOSleep(1);   // eight slots
        if (rc) {count(15); ifnet_stat_increment_out(gIf, 0, 0, 1);} else ifnet_stat_increment_out(gIf, 1, bytes, 0);
    } else if (what != CellNetDrop) {
        if ((m = frame(nullptr, reply, (size_t)what))) queue(1, m);
    }
}
void toSystem(mbuf_t m) {
    mbuf_setnextpkt(m, nullptr);
    struct ifnet_stat_increment_param inc = {};
    inc.packets_in = 1; inc.bytes_in = (uint32_t)mbuf_pkthdr_len(m);
    mbuf_pkthdr_setrcvif(m, gIf);
    bpf_tap_in(gIf, DLT_EN10MB, m, nullptr, 0);   // the DHCP client and its check of the router read here
    mbuf_pkthdr_setheader(m, mbuf_data(m));
    mbuf_adj(m, 14);
    ifnet_input(gIf, m, &inc);                    // takes the packet either way
}
void worker(void *context, wait_result_t) {
    uint8_t *buffer = static_cast<uint8_t *>(context);
    for (;;) {
        mbuf_t list[2];
        IOLockLock(gQueueLock);
        while (!gHead[0] && !gHead[1]) IOLockSleep(gQueueLock, &gHead, THREAD_UNINT);
        for (unsigned i = 0; i < 2; ++i) {list[i] = gHead[i]; gHead[i] = gTail[i] = nullptr; gLength[i] = 0;}
        IOLockUnlock(gQueueLock);
        for (mbuf_t m = list[1], next; m; m = next) {next = mbuf_nextpkt(m); toSystem(m);}
        for (mbuf_t m = list[0], next; m; m = next) {next = mbuf_nextpkt(m); mbuf_setnextpkt(m, nullptr); toModem(m, buffer);}
    }
}

errno_t cell_output(ifnet_t, mbuf_t m) {
    if (mbuf_pkthdr_len(m) < 14) {mbuf_freem(m); return 0;}
    bpf_tap_out(gIf, DLT_EN10MB, m, nullptr, 0);
    if (gLinkUp) queue(0, m); else mbuf_freem(m);
    return 0;
}
void cell_event(ifnet_t, const struct kev_msg *) {}
errno_t cell_ioctl(ifnet_t, unsigned long command, void *data) {
    switch (command) {
    case SIOCGIFMEDIA: {
        struct ifmediareq *m = static_cast<struct ifmediareq *>(data);
        m->ifm_current = m->ifm_active = IFM_ETHER | IFM_AUTO;
        m->ifm_mask = 0;
        m->ifm_status = IFM_AVALID | (gLinkUp ? IFM_ACTIVE : 0);
        m->ifm_count = 1;
        return 0;
    }
    case SIOCSIFFLAGS: case SIOCSIFMTU: case SIOCADDMULTI: case SIOCDELMULTI: case SIOCSIFADDR: case SIOCSIFMEDIA: return 0;
    default: return EOPNOTSUPP;
    }
}
void link(bool up) {
    if (gLinkUp == up) return;
    gLinkUp = up;
    native_net_stats[3] = up;
    ifnet_set_flags(gIf, up ? IFF_RUNNING : 0, IFF_RUNNING);
    struct net_event_data data = {};
    data.if_family = IFNET_FAMILY_ETHERNET;
    data.if_unit = Unit;
    memcpy(data.if_name, "en", 3);
    struct kev_msg msg = {};
    msg.vendor_code = KEV_VENDOR_APPLE; msg.kev_class = KEV_NETWORK_CLASS; msg.kev_subclass = KEV_DL_SUBCLASS;
    msg.event_code = up ? KEV_DL_LINK_ON : KEV_DL_LINK_OFF;
    msg.dv[0].data_length = sizeof data; msg.dv[0].data_ptr = &data;
    (void)cell_kev_post(&msg);
}
int make() {
    static const uint8_t everyone[6] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
    struct ifnet_init_eparams p = {};   // as WifiNet.cpp makes en0, which says why NX_NOAUTO
    p.ver = IFNET_INIT_CURRENT_VERSION; p.len = sizeof p; p.flags = IFNET_INIT_LEGACY | IFNET_INIT_NX_NOAUTO;
    p.name = "en"; p.unit = Unit; p.family = IFNET_FAMILY_ETHERNET; p.type = IFT_ETHER;
    p.output = cell_output; p.demux = ether_demux; p.add_proto = ether_add_proto; p.del_proto = ether_del_proto; p.check_multi = ether_check_multi;
    p.framer = ether_frameout; p.ioctl = cell_ioctl; p.event = cell_event; p.broadcast_addr = everyone; p.broadcast_len = 6;
    uint8_t *buffer = static_cast<uint8_t *>(IOMallocData(1600));
    if (!buffer) return -12;
    ifnet_t made = nullptr;
    errno_t error = ifnet_allocate_extended(&p, &made);
    if (error || !made) {IOFreeData(buffer, 1600); return error ? -error : -12;}
    ifnet_set_mtu(made, gNet.mtu);
    ifnet_set_flags(made, IFF_BROADCAST | IFF_SIMPLEX | IFF_MULTICAST, 0xffff);
    ifnet_set_hdrlen(made, 14);
    ifnet_set_addrlen(made, 6);
    if ((error = ifnet_attach(made, nullptr))) {ifnet_release(made); IOFreeData(buffer, 1600); return -error;}
    ifnet_set_lladdr(made, gNet.mac, 6);
    gIf = made;   // for good
    native_net_stats[4] = 1;
    if ((error = bpf_attach(made, DLT_EN10MB, 14, nullptr, nullptr))) return -error;
    thread_t thread = nullptr;
    if (kernel_thread_start(worker, buffer, &thread) != KERN_SUCCESS) return -11;
    thread_deallocate(thread);
    ifnet_set_flags(made, IFF_UP, IFF_UP);
    if (!amethyst_net_publish("en8", gNet.mac)) return -19;
    native_net_stats[4] = 2;
    return 0;
}
}  // namespace

bool cellnet_init(uint64_t limit) {
    gNetLock = IOLockAlloc();
    gQueueLock = IOLockAlloc();
    if (!gNetLock || !gQueueLock) return false;
    cell_net_init(&gNet, limit);
    native_net_stats[0] = (int32_t)(limit >> 20);
    return true;
}
bool cellnet_open(const uint8_t address[4], const uint8_t dns[4], const uint8_t dns2[4], uint32_t mtu) {
    if (native_net_stats[4] < 0) return false;
    IOLockLock(gNetLock);
    const bool usable = cell_net_open(&gNet, address, dns, dns2, mtu);
    IOLockUnlock(gNetLock);
    if (!usable) return false;
    if (!gIf) {
        const int rc = make();
        if (rc) {native_net_stats[4] = rc; cellnet_close(); return false;}
    }
    ifnet_set_mtu(gIf, gNet.mtu);
    // It costs money and has a limit: apps and iOS's own downloads hold back, as on a metered network with Low Data Mode.
    ifnet_set_eflags(gIf, IFEF_EXPENSIVE, IFEF_EXPENSIVE);
    if_set_xflags(gIf, IFXF_CONSTRAINED);
    link(true);
    return true;
}
void cellnet_close(void) {
    if (gIf) link(false);
    IOLockLock(gNetLock);
    cell_net_close(&gNet);
    IOLockUnlock(gNetLock);
}
bool cellnet_full(void) {
    IOLockLock(gNetLock);
    const bool full = cell_net_full(&gNet);
    row();
    IOLockUnlock(gNetLock);
    return full;
}
void cellnet_packet(void *, uint32_t mux, const uint8_t *ip, uint32_t bytes, uint32_t) {
    uint8_t header[14];
    if (mux != DATA_MUX || !gLinkUp) return;
    IOLockLock(gNetLock);
    const int mine = cell_net_input(&gNet, ip, bytes, header);
    IOLockUnlock(gNetLock);
    if (!mine) return;
    if (mbuf_t m = frame(header, ip, bytes)) queue(1, m);
}
