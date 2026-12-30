// SPDX-License-Identifier: BSD-2-Clause-Patent
// Asks the running modem four read-only questions (CellQuery.h) through AmethystModem.h and leaves the answers in the [cell] log row.
//
// Off by default: /chosen amethyst-cell = 1 (u32), and the modem driver must be on as well (amethyst-modem=13 or 14; see REPORT-cell.md).
// It never sets anything: not the radio, the SIM, bands, carrier configuration or NV. There is no switch for any of that.
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IORegistryEntry.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include "AmethystModem.h"
#include "CellQuery.h"

extern "C" {
// [0] state (CellQuery.h; also -1 no place at the modem driver, -5 no modem in time), [1] error, [2] switch, [3] rounds, [4] sent,
// [5] answered, [6] late, [7] mode, [8] slots, [9] and [10] card | app << 8 | pin << 16, [11] registered, [12] radio, [13] LTE dBm,
// [14] NR dBm, [15] damaged answers
volatile int32_t native_cell_stats[16] __attribute__((used));
void amethyst_cell_start(void);
int amethyst_modem_register(const AmethystModemClient *, void *) __attribute__((weak_import));
}

namespace {
IOLock *gLock;          // held for CellQuery calls only, never around a call into the modem driver
cell_query gQuery;
volatile int gBase = -1;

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
    const cell_query &q = gQuery;
    const int32_t v[] = {q.state, q.error, 1, (int32_t)q.rounds, (int32_t)q.sent, (int32_t)q.answered, (int32_t)q.timeouts, q.mode, q.cards,
                         q.card[0].state | q.card[0].app << 8 | q.card[0].pin << 16, q.card[1].state | q.card[1].app << 8 | q.card[1].pin << 16,
                         q.registered, q.radio, q.lte_rsrp, q.nr_rsrp, (int32_t)q.bad};
    for (unsigned i = 0; i < sizeof v / sizeof v[0]; ++i) native_cell_stats[i] = v[i];
}
void onLink(void *, int up) {
    IOLockLock(gLock);
    cell_link(&gQuery, up);
    IOLockUnlock(gLock);
}
void onService(void *, uint32_t service, uint32_t, uint32_t node, uint32_t port, int up) {
    IOLockLock(gLock);
    cell_service(&gQuery, service, node, port, up);
    IOLockUnlock(gLock);
}
void onData(void *, uint32_t port, uint32_t node, uint32_t from, const uint8_t *body, uint32_t length) {
    const int base = gBase;
    if (base < 0 || port < (uint32_t)base || port - (uint32_t)base >= CellServices) return;
    IOLockLock(gLock);
    cell_data(&gQuery, now(), port - (uint32_t)base, node, from, body, length);
    IOLockUnlock(gLock);
}

void cellThread(void *, wait_result_t) {
    static const AmethystModemClient client = {onLink, onService, onData, nullptr};
    static const uint32_t services[CellServices] = {2, 11, 3};
    const int base = amethyst_modem_register ? amethyst_modem_register(&client, nullptr) : -19;
    if (base < 0) {
        native_cell_stats[1] = base;
        native_cell_stats[0] = -1;
        return;
    }
    gBase = base;
    // At most 10 minutes for the modem, then at most 15 for the questions.
    unsigned waited = 0;
    int state;
    while (!(state = amethyst_modem_state()) && waited < 600000) {IOSleep(500); waited += 500;}
    if (state != 1) {
        native_cell_stats[1] = state ? -19 : -60;
        native_cell_stats[0] = -5;
        return;
    }
    for (waited = 0; waited < 900000; waited += 100) {
        cell_out out;
        IOLockLock(gLock);
        const int send = cell_next(&gQuery, now(), &out);
        IOLockUnlock(gLock);
        int rc = 0;
        if (send) rc = cell_request_allowed(services[out.slot], out.body, sizeof out.body)
            ? amethyst_modem_send((uint32_t)base + out.slot, out.node, out.port, out.body, sizeof out.body) : -1;
        IOLockLock(gLock);
        if (send) cell_sent(&gQuery, now(), rc);
        const int32_t at = gQuery.state;
        publish();
        IOLockUnlock(gLock);
        if (at < 0 || at > 1) return;
        IOSleep(100);
    }
}
} // namespace

extern "C" void amethyst_cell_start(void) {
    static volatile uint32_t once;
    if (__atomic_exchange_n(&once, 1u, __ATOMIC_ACQ_REL)) return;
    if (chosen("amethyst-cell") != 1 || !(gLock = IOLockAlloc())) return;
    cell_init(&gQuery);
    gQuery.online = chosen("amethyst-modem-radio") == 1;   // AmethystModem.cpp turns it on; nothing here does
    publish();
    thread_t thread;
    if (kernel_thread_start(cellThread, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
}
