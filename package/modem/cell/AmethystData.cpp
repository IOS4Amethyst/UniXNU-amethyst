// SPDX-License-Identifier: BSD-2-Clause-Patent
// Runs the mobile data test of CellData.h once: messages through AmethystModem.h, packets through AmethystIpa.h, results in the [data] row.
//
// Off without /chosen amethyst-data = 1 (u32). It also needs amethyst-modem=14, amethyst-ipa=9 and amethyst-modem-radio=1, and turns none of
// them on. iOS does not see that connection.
//
// With /chosen amethyst-cellnet = N instead (u32, megabytes of mobile data for this boot) the same session is held for iOS, as the interface
// en8 of AmethystCellNet.cpp: up after 20 s without Wi-Fi, down when Wi-Fi is back or the N MB are used.
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IORegistryEntry.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include "AmethystCellNet.h"
#include "AmethystIpa.h"
#include "AmethystModem.h"
#include "CellData.h"
#include "CellNet.h"

extern "C" {
// [0] switch, [1] state, [2] step, [3] QMI error, [4] call end reason, [5] and [6] verbose type and reason, [7] access point tried, [8] SIM
// application state, [9] activated, [10] registered, [11] MTU, [12] questions, [13] answers, [14] pings, [15] echoes, [16] other packets,
// [17] ms of the last answer
volatile int32_t native_data_stats[18] __attribute__((used));
extern volatile int32_t native_net_stats[19];     // AmethystCellNet.cpp
extern volatile int32_t native_modem_stats[24];   // [21]: the operating mode, 0 online (AmethystModem.cpp)
void amethyst_data_start(void);
uint32_t amethyst_cellnet_limit(void);            // megabytes, 0 off; BootWatchdogPolicy.c asks too
}

namespace {
IOLock *gLock;          // held for CellData calls only, never around a call into another driver
cell_data_test gTest;
volatile int gBase = -1;
bool gHeld;

uint32_t chosen(const char *name) {
    uint32_t value = 0;
    IORegistryEntry *entry = IORegistryEntry::fromPath("/chosen", gIODTPlane);
    if (!entry) return 0;
    OSData *data = OSDynamicCast(OSData, entry->getProperty(name));
    if (data && data->getLength() == 4) memcpy(&value, data->getBytesNoCopy(), 4);
    entry->release();
    return value;
}
uint32_t now() {
    uint64_t ticks, ns;
    clock_get_uptime(&ticks);
    absolutetime_to_nanoseconds(ticks, &ns);
    return (uint32_t)(ns / 1000000);
}
void publish() {        // gLock held
    const cell_data_test &t = gTest;
    const int32_t v[] = {1, t.state, (int32_t)t.step, t.error, t.call_end, t.verbose_type, t.verbose_reason, (int32_t)t.apn, t.app, (int32_t)t.activated,
                         t.registered, (int32_t)t.mtu, (int32_t)t.questions, (int32_t)t.answers, (int32_t)t.pings, (int32_t)t.echoes, (int32_t)t.foreign,
                         (int32_t)t.rtt_ms};
    for (unsigned i = 0; i < sizeof v / sizeof v[0]; ++i) native_data_stats[i] = v[i];
}
void onLink(void *, int up) {
    IOLockLock(gLock);
    cell_data_link(&gTest, up);
    IOLockUnlock(gLock);
}
void onService(void *, uint32_t service, uint32_t, uint32_t node, uint32_t port, int up) {
    IOLockLock(gLock);
    cell_data_service(&gTest, service, node, port, up);
    IOLockUnlock(gLock);
}
void onMessage(void *, uint32_t port, uint32_t node, uint32_t from, const uint8_t *body, uint32_t length) {
    const int base = gBase;
    if (base < 0 || port < (uint32_t)base || port - (uint32_t)base >= DataServices) return;
    IOLockLock(gLock);
    cell_data_message(&gTest, now(), port - (uint32_t)base, node, from, body, length);
    IOLockUnlock(gLock);
}
void onPacket(void *, uint32_t mux, const uint8_t *ip, uint32_t bytes, uint32_t) {
    IOLockLock(gLock);
    cell_data_packet(&gTest, now(), mux, ip, bytes);
    IOLockUnlock(gLock);
}

// One round for the held session; how long to sleep after it.
unsigned hold(cell_policy &policy) {
    const bool wifi = amethyst_wifi_joined(), want = cell_policy_want(&policy, now(), wifi, cellnet_full());
    static bool shown;   // the interface's link is up
    native_net_stats[1] = want;
    native_net_stats[2] = wifi;
    IOLockLock(gLock);
    gTest.release = !want;
    const bool open = want && cell_data_open(&gTest), ended = gTest.state < 0 || gTest.state > 1;
    const int state = gTest.state;
    uint8_t address[4], dns[4], dns2[4];
    memcpy(address, gTest.address, 4); memcpy(dns, gTest.dns, 4); memcpy(dns2, gTest.dns2, 4);
    const uint32_t mtu = gTest.mtu;
    IOLockUnlock(gLock);
    if (shown && !open) {cellnet_close(); shown = false;}
    if (!shown && open) {
        shown = cellnet_open(address, dns, dns2, mtu);
        if (shown) {native_net_stats[17] = native_net_stats[17] + 1; cell_policy_online(&policy);}
    }
    if (ended && want) {
        static bool counted;
        if (state != 2 && !counted) {native_net_stats[18] = native_net_stats[18] + 1; counted = true;}
        if (amethyst_ipa_state() == 1 && cell_policy_again(&policy, now(), state)) {
            counted = false;
            IOLockLock(gLock);
            (void)cell_data_again(&gTest, now());
            IOLockUnlock(gLock);
        }
    }
    return open || (ended && !want) ? 250 : 50;
}

void dataThread(void *, wait_result_t) {
    static const AmethystModemClient client = {onLink, onService, onMessage, nullptr};
    static const uint32_t services[DataServices] = {11, 3, 0x2f, 0x1a, 1};
    const int base = amethyst_modem_register(&client, nullptr);
    if (base < 0) {
        native_data_stats[3] = base;
        native_data_stats[1] = -1;
        return;
    }
    gBase = base;
    amethyst_ipa_receiver(gHeld ? cellnet_packet : onPacket, nullptr);
    cell_policy policy = {};
    for (unsigned waited = 0; gHeld || waited < 900000; waited += 50) {   // the test: 15 minutes at most
        cell_data_out out;
        const unsigned rest = gHeld ? hold(policy) : 50;
        const int online = (!gHeld || native_net_stats[1]) && amethyst_modem_state() == 1 && native_modem_stats[21] == 0, path = amethyst_ipa_state() == 1;
        IOLockLock(gLock);
        const int send = cell_data_next(&gTest, now(), online, path, &out);
        IOLockUnlock(gLock);
        int rc = 0;
        if (send && out.packet) rc = amethyst_ipa_send(DATA_MUX, out.body, out.packet);
        else if (send) rc = cell_data_allowed(services[out.slot], out.body, out.length)
            ? amethyst_modem_send((uint32_t)base + out.slot, out.node, out.port, out.body, out.length) : -1;
        IOLockLock(gLock);
        if (send) cell_data_sent(&gTest, now(), rc);
        const bool over = gTest.state > 1 || (gTest.state < 0 && !gTest.handle);
        publish();
        IOLockUnlock(gLock);
        if (over && !gHeld) return;
        IOSleep(rest);
    }
}
} // namespace

extern "C" uint32_t amethyst_cellnet_limit(void) {return chosen("amethyst-cellnet");}
extern "C" void amethyst_data_start(void) {
    static volatile uint32_t once;
    if (__atomic_exchange_n(&once, 1u, __ATOMIC_ACQ_REL)) return;
    const uint32_t megabytes = amethyst_cellnet_limit();
    if ((!megabytes && chosen("amethyst-data") != 1) || !(gLock = IOLockAlloc())) return;
    cell_data_init(&gTest);
    if (megabytes) {
        if (!cellnet_init((uint64_t)(megabytes < 100000 ? megabytes : 100000) << 20)) return;
        cell_data_hold(&gTest);
        gHeld = true;
    }
    publish();
    thread_t thread;
    if (kernel_thread_start(dataThread, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
}
