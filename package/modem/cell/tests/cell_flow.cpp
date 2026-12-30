// SPDX-License-Identifier: BSD-2-Clause-Patent
// AmethystCell.cpp itself against a stand-in for the modem driver. argv[1]: 0 switch absent, 1 normal, 2 modem never comes, 3 driver off, 4 radio switched on, 5 the modem still starts at first.
#include <stdio.h>
#include <stdlib.h>
#include <IOKit/IOLib.h>
#include "AmethystModem.h"
#include "CellQuery.h"
#define CHECK(x) do {if (!(x)) {printf("FAIL line %d: %s\n", __LINE__, #x); exit(1);}} while (0)
extern "C" {extern volatile int32_t native_cell_stats[16]; void amethyst_cell_start(void);}

static int mode, held, sends, threads;
static uint64_t ms;
static AmethystModemClient client;
int gIODTPlane;
void IOLockLock(IOLock *) {CHECK(!held); held = 1;}
void IOLockUnlock(IOLock *) {CHECK(held); held = 0;}
void IOSleep(unsigned n) {CHECK(!held); ms += n;}
void clock_get_uptime(uint64_t *t) {*t = ms * 1000000;}
IORegistryEntry *IORegistryEntry::fromPath(const char *p, int) {static IORegistryEntry e; return strcmp(p, "/chosen") ? nullptr : &e;}
OSObject *IORegistryEntry::getProperty(const char *n) {
    static OSData d;
    const bool radio = !strcmp(n, "amethyst-modem-radio");
    CHECK(radio || !strcmp(n, "amethyst-cell"));
    if (radio && mode != 4) return nullptr;
    d.value = 1;
    return mode ? &d : nullptr;
}
int kernel_thread_start(void (*f)(void *, wait_result_t), void *a, thread_t *) {threads++; f(a, 0); return 0;}

extern "C" int amethyst_modem_register(const AmethystModemClient *c, void *context) {
    CHECK(!held);
    if (mode == 3) return -19;
    client = *c;
    client.link(context, 1);           // the driver reports the present state from inside the call
    client.service(context, 2, 1, 0, 40, 1);
    client.service(context, 3, 1, 0, 41, 1);
    client.service(context, 11, 1, 0, 42, 1);
    return 0x5040;
}
extern "C" int amethyst_modem_state(void) {CHECK(!held); return mode != 2 && ms >= 3000;}
extern "C" int amethyst_modem_send(uint32_t from, uint32_t node, uint32_t port, const void *body, uint32_t length) {
    const uint8_t *b = (const uint8_t *)body;
    CHECK(!held && ms >= 3000 && node == 0 && from - 0x5040 < 3);
    const uint32_t service = port == 40 ? 2 : port == 41 ? 3 : 11;
    CHECK(cell_request_allowed(service, b, length));
    sends++;
    uint8_t r[] = {2, b[1], b[2], b[3], b[4], 11, 0, 2, 4, 0, 0, 0, 0, 0, 1, 1, 0, 1};
    if (b[3] != 0x2d) r[5] = 7;
    if (mode == 4) r[17] = 0;          // online
    if (mode == 5 && sends < 3) r[17] = 5;
    client.data(nullptr, from + 1, node, port, r, r[5] + 7u);   // another client's or slot's port: ignored
    client.data(nullptr, 7, node, port, r, r[5] + 7u);
    client.data(nullptr, from, node, port, r, r[5] + 7u);       // answered before the send returns
    return 0;
}
int main(int, char **argv) {
    mode = atoi(argv[1]);
    amethyst_cell_start();
    amethyst_cell_start();
    volatile int32_t *s = native_cell_stats;
    if (!mode) CHECK(!threads && !s[2] && !sends);
    if (mode == 1) CHECK(threads == 1 && s[0] == 2 && s[3] == (int)CELL_ROUNDS && s[4] == 40 && s[5] == 40 && s[7] == 1 && !s[6] && sends == 40);
    if (mode == 4) CHECK(s[0] == 2 && s[7] == 0 && sends == 40);
    if (mode == 5) CHECK(s[0] == 2 && s[7] == 1 && sends == 42);
    if (mode == 2) CHECK(s[0] == -5 && s[1] == -60 && !sends && ms <= 600500);
    if (mode == 3) CHECK(s[0] == -1 && s[1] == -19 && !sends);
    printf("PASS cell_flow %d\n", mode);
}
