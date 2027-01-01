// SPDX-License-Identifier: BSD-2-Clause
// AmethystBaseband.cpp against a stand-in for the modem driver and the kernel (tests/cell_flow.cpp is the model): the switch, the
// registration, the published services, the QMUX channels as AppleBasebandPCIInterface's user client sees them, the SAHARA channel's
// hello, the data port sequence, and a released client going back to the modem. argv[1]:
//   0 switch absent, 1 normal, 2 modem never comes, 3 register refused, 4 class registration refused, 5 no resource service
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <unistd.h>
#include <IOKit/IOLib.h>
#include "AmethystModem.h"
#include "bb_sahara.h"
#include "bb_channels.h"
#include "bb_data.h"
#define CHECK(x) do { if (!(x)) { printf("FAIL line %d: %s\n", __LINE__, #x); exit(1); } } while (0)
extern "C" {
extern volatile int32_t native_baseband_stats[16];
void amethyst_baseband_start(void);
}

static int mode, threads, register_calls, close_calls, board_calls;
static uint64_t ms;
static AmethystModemClient client;
static void *client_context;

/* a real mutex (the worker and main take it), plus the owner kept per thread so a nested lock on the same thread fails as it would */
static __thread IOLock *held;
void IOLockLock(IOLock *l) { CHECK(!held && l); pthread_mutex_lock(&l->m); held = l; }
void IOLockUnlock(IOLock *l) { CHECK(held && l == held); held = nullptr; pthread_mutex_unlock(&l->m); }
void IOSleep(unsigned n) { CHECK(!held); ms += n; usleep(200); }
void IOLockWakeup(IOLock *, void *, bool) {}
int IOLockSleepDeadline(IOLock *, void *, uint64_t, int) { return THREAD_TIMED_OUT; }
void clock_get_uptime(uint64_t *t) { *t = ms * 1000000; }
void clock_interval_to_deadline(uint32_t, uint32_t, uint64_t *d) { *d = 0; }
void *IOMallocData(size_t n) { return malloc(n); }
void IOFreeData(void *p, size_t) { free(p); }
void *IOMallocZeroData(size_t n) { return calloc(1, n); }
IOMemoryDescriptor *IOMemoryDescriptor::withAddressRange(mach_vm_address_t a, uint32_t len, uint32_t, task_t) {
    IOMemoryDescriptor *m = new IOMemoryDescriptor();
    m->len = len;
    m->buf = (uint8_t *)(uintptr_t)a;
    return m;
}
uint32_t IOMemoryDescriptor::readBytes(uint32_t, void *to, uint32_t len) { memcpy(to, buf, len); return len; }
uint32_t IOMemoryDescriptor::writeBytes(uint32_t, const void *from, uint32_t len) { memcpy(buf, from, len); return len; }
thread_call_t thread_call_allocate(thread_call_func_t, void *) { return nullptr; }
bool thread_call_enter(thread_call_t) { return false; }
kmod_info_t g_kernel_kmod_info = { "amethyst" };
int gIODTPlane;

/* the worker loops for ever(bench): run it on a thread of its own and let main go on */
int kernel_thread_start(void (*f)(void *, wait_result_t), void *a, thread_t *t) {
    threads++;
    *t = (thread_t)1;
    static void (*entry)(void *, wait_result_t);
    entry = f;
    pthread_t th;
    pthread_create(&th, nullptr, [](void *p) -> void * { entry(p, 0); return nullptr; }, a);
    pthread_detach(th);
    return KERN_SUCCESS;
}

/* The published services: the bridge calls setProperty(key, name) for each interface, then start(provider), registerService(). */
struct service { IOService *service; const char *name; };
static service services[64];
static int service_count;
static IOService *resource;

IOService *IOService::getResourceService() { return resource; }
bool IOService::init() { return true; }
bool IOService::attach(IOService *) { return true; }
void IOService::detach(IOService *) {}
bool IOService::start(IOService *) { return true; }
void IOService::registerService() {
    CHECK(service_count < 64);
    services[service_count].service = this;
    service_count++;
}
bool IOService::setProperty(const char *key, const char *value) {
    if (!strcmp(key, "ABPInterfaceProtocol") && service_count < 64) services[service_count].name = value;
    return true;
}
bool IOService::setProperty(const char *, OSObject *) { return true; }
bool IOService::matchPropertyTable(OSDictionary *, SInt32 *) { return true; }
bool IOService::matchPropertyTable(OSDictionary *) { return true; }
IOReturn IOService::newUserClient(task_t, void *, UInt32, OSDictionary *, IOUserClient **) { return kIOReturnUnsupported; }
IOReturn IOService::newUserClient(task_t, void *, UInt32, IOUserClient **) { return kIOReturnUnsupported; }
void IOService::terminate() {}
IOReturn IOUserClient::sendAsyncResult64(OSAsyncReference64, IOReturn, io_user_reference_t *, UInt32) { return kIOReturnSuccess; }
IOReturn IOUserClient::externalMethod(uint32_t, IOExternalMethodArguments *, IOExternalMethodDispatch *, OSObject *, void *) {
    return kIOReturnUnsupported;
}

extern "C" OSReturn OSKextRegisterBoardClasses(const char *, void (*init)(void)) {
    board_calls++;
    if (mode == 4) return 1;
    if (init) init();      // the kext's static init, called as the kernel does when the classes are registered
    return 0;
}
extern "C" bool amethyst_chosen_u32(const char *name, uint32_t *value) {
    CHECK(!strcmp(name, "amethyst-baseband"));
    if (mode == 0) return false;
    *value = 1;
    return true;
}

/* the modem driver's side: the bridge is the 4th client, its ports 0x5040 .. 0x507f */
static int mod_sends;
static uint32_t last_from, last_node, last_port, last_len;
static uint8_t last_body[256];
extern "C" int amethyst_modem_register(const AmethystModemClient *c, void *context) {
    CHECK(!held);
    register_calls++;
    if (mode == 3) return -19;
    client = *c;
    client_context = context;
    client.link(context, 1);
    client.service(context, 0x02, 0, 1, 40, 1);    // DMS
    client.service(context, 0x0b, 0, 1, 41, 1);    // UIM
    client.service(context, 0x01, 0, 1, 42, 1);    // WDS (CommCenter's data side)
    client.service(context, 0x2f, 0, 1, 43, 1);    // DPM (the bridge's data port setup)
    client.service(context, 0x1a, 0, 1, 44, 1);    // WDA
    return 0x5040;
}
extern "C" int amethyst_modem_state(void) { CHECK(!held); return mode != 2 && ms >= 3000; }
extern "C" int amethyst_modem_send(uint32_t from, uint32_t node, uint32_t port, const void *body, uint32_t length) {
    char tag[32];
    CHECK(!held && node == 1 && from - 0x5040 < 64 && length <= sizeof last_body);
    memcpy(last_body, body, length);
    last_from = from; last_node = node; last_port = port; last_len = length;
    mod_sends++;
    (void)tag;
    return 0;
}
extern "C" int amethyst_modem_close_port(uint32_t port) { CHECK(!held); close_calls++; (void)port; return 0; }

/* QMUX frame from the host: 6-byte header, control flags 0 (the direction bit is the modem's), then the SDU */
static uint32_t qmux(uint8_t *f, uint32_t service, uint32_t cid, const uint8_t *sdu, uint32_t n) {
    f[0] = 1; f[1] = (uint8_t)(5 + n); f[2] = 0; f[3] = 0; f[4] = (uint8_t)service; f[5] = (uint8_t)cid;
    memcpy(f + 6, sdu, n);
    return 6 + n;
}
/* the CTL GetClientId request SDU: flags 0, txn, id 0x22, TLV 0x01 {service} */
static uint32_t ctl_get_client(uint8_t *s, uint32_t txn, uint32_t service) {
    s[0] = 0; s[1] = (uint8_t)txn; s[2] = 0x22; s[3] = 0; s[4] = 4; s[5] = 0; s[6] = 1; s[7] = 1; s[8] = 0; s[9] = (uint8_t)service;
    return 10;
}
static void wait_for(volatile int *flag, const char *what) {
    for (int i = 0; i < 4000 && !*flag; i++) usleep(500);
    if (!*flag) { printf("timeout waiting for %s\n", what); exit(1); }
}

static IOUserClient *open_channel(const char *name) {
    for (int i = 0; i < service_count; i++)
        if (services[i].name && !strcmp(services[i].name, name)) {
            IOUserClient *uc = nullptr;
            const IOReturn r = services[i].service->newUserClient(0, nullptr, 0, nullptr, &uc);
            CHECK(r == kIOReturnSuccess && uc);
            return uc;
        }
    printf("no service %s\n", name);
    exit(1);
}
static IOReturn method(IOUserClient *uc, uint32_t selector, IOExternalMethodArguments *a) {
    return uc->externalMethod(selector, a, nullptr, nullptr, nullptr);
}

int main(int, char **argv) {
    mode = atoi(argv[1]);
    resource = mode == 5 ? nullptr : new IOService();
    amethyst_baseband_start();
    amethyst_baseband_start();     // once only
    volatile int32_t *s = native_baseband_stats;

    if (mode == 0) CHECK(!threads && !register_calls && s[0] == 0 && s[1] == 0);
    if (mode == 2) { wait_for(&s[1], "state"); CHECK(s[1] == -4 && !register_calls && threads == 1); }
    if (mode == 3) { wait_for(&s[1], "state"); CHECK(s[1] == -2 && register_calls == 1); }
    if (mode == 4) { wait_for(&s[1], "state"); CHECK(s[1] == -2 && register_calls == 1); }
    if (mode == 5) {
        /* no resource service: the static init that the class registration runs publishes nothing and says -3 */
        for (int i = 0; i < 4000 && s[1] != -3; i++) usleep(500);
        CHECK(s[1] == -3 && board_calls == 1 && service_count == 0);
    }
    if (mode != 1) { printf("PASS bridge_flow %d\n", mode); return 0; }

    /* the worker: state 1 after the wait, register → 0x5040, board classes → the services published */
    wait_for(&s[1], "published");
    CHECK(s[0] == 1 && s[1] == 1 && register_calls == 1 && board_calls == 1 && threads == 1);
    for (int i = 0; i < 200 && service_count < 22; i++) usleep(1000);
    CHECK(service_count == 22);
    CHECK(s[2] == 5 && s[3] == 0 && s[13] == 22);     // 5 QMI services, 22 published services

    /* qmux1: open, then a CTL GetClientId for UIM */
    IOUserClient *qmux1 = open_channel("qmux1");
    IOExternalMethodArguments a = {};
    uint64_t in[8] = { 0 };
    a.scalarInput = in; a.scalarInputCount = 1;
    CHECK(method(qmux1, 0, &a) == kIOReturnSuccess);           // open

    uint8_t frame[512], buf[512], sdu[64];
    uint32_t n = ctl_get_client(sdu, 7, 0x0b);
    n = qmux(frame, 0, 0, sdu, n);
    IOExternalMethodArguments w = {};
    w.structureInput = frame; w.structureInputSize = n;
    CHECK(method(qmux1, 2, &w) == kIOReturnSuccess);           // write: the CTL request

    /* the answer is queued: read it synchronously into a user buffer */
    IOExternalMethodArguments r = {};
    r.structureOutput = buf; r.structureOutputSize = sizeof buf;
    CHECK(method(qmux1, 3, &r) == kIOReturnSuccess);
    CHECK(r.structureOutputSize > 6 + 6);
    CHECK(buf[0] == 1 && buf[4] == 0 && buf[5] == 0);           // a QMUX frame for the CTL channel
    CHECK(buf[6] == 1 && buf[7] == 7 && buf[8] == 0x22 && buf[9] == 0);   // the CTL answer for txn 7, GetClientId
    /* result 0, then TLV 0x01 {0x0b, cid 1} */
    CHECK(buf[12] == 2 && buf[13] == 4 && buf[14] == 0 && buf[15] == 0 && buf[16] == 0 && buf[17] == 0 && buf[18] == 0);
    CHECK(buf[19] == 1 && buf[20] == 2 && buf[21] == 0 && buf[22] == 0x0b && buf[23] == 1);

    /* a QMI request from that UIM client: to the modem from local port 0x5040 + slot */
    uint8_t q[64] = { 0x00, 0x01, 0x00, 0x20, 0x00, 0x00, 0x00 };
    n = qmux(frame, 0x0b, 1, q, sizeof q);
    w.structureInput = frame; w.structureInputSize = n;
    CHECK(method(qmux1, 2, &w) == kIOReturnSuccess);
    for (int i = 0; i < 4000 && !mod_sends; i++) usleep(500);
    CHECK(mod_sends == 1 && last_node == 1 && last_port == 41 && last_from - 0x5040 < 64 && last_len == sizeof q);
    CHECK(last_body[0] == 0 && last_body[3] == 0x20);

    /* the modem's answer comes back in on the client's port and is queued for the reader */
    uint8_t resp[64] = { 0x02, 0x01, 0x00, 0x20, 0x00, 0x00, 0x00 };
    client.data(client_context, last_from, 1, 1, resp, sizeof resp);
    r.structureOutput = buf; r.structureOutputSize = sizeof buf;
    CHECK(method(qmux1, 3, &r) == kIOReturnSuccess);
    CHECK(r.structureOutputSize == 6 + sizeof resp && buf[4] == 0x0b && buf[5] == 1 && buf[6] == 0x02);

    /* close the channel */
    a.scalarInput = in; a.scalarInputCount = 0;
    CHECK(method(qmux1, 1, &a) == kIOReturnSuccess);
    qmux1->release();

    /* pbl: sendImage arms the sahhara channel's hello on the next open */
    IOUserClient *pbl = open_channel("pbl");
    CHECK(method(pbl, 0, &a) == kIOReturnSuccess);
    uint64_t img[2] = { 0, 0x1000 };
    IOExternalMethodArguments si = {};
    si.scalarInput = img; si.scalarInputCount = 2;
    CHECK(method(pbl, 4, &si) == kIOReturnSuccess);           // sendImage
    IOUserClient *sahara = open_channel("sahara");
    CHECK(method(sahara, 0, &a) == kIOReturnSuccess);         // open → the SAHARA hello
    r.structureOutput = buf; r.structureOutputSize = sizeof buf;
    CHECK(method(sahara, 3, &r) == kIOReturnSuccess);
    CHECK(r.structureOutputSize == 0x30 && buf[0] == CBS_HELLO);
    sahara->release();
    pbl->release();

    /* the data port sequence: a WDS client, then DPM open and WDA set data format go to the modem */
    IOUserClient *qmux1b = open_channel("qmux1");
    CHECK(method(qmux1b, 0, &a) == kIOReturnSuccess);
    n = ctl_get_client(sdu, 8, 0x01);
    n = qmux(frame, 0, 0, sdu, n);
    w.structureInput = frame; w.structureInputSize = n;
    CHECK(method(qmux1b, 2, &w) == kIOReturnSuccess);
    r.structureOutput = buf; r.structureOutputSize = sizeof buf;
    CHECK(method(qmux1b, 3, &r) == kIOReturnSuccess && buf[22] == 0x01);
    qmux1b->release();
    /* the DPM request the bridge makes for itself: from a port of its own, service 0x2f (the 5th server, node 1 port 43) */
    for (int i = 0; i < 4000 && last_port != 43 && last_port != 44; i++) usleep(500);
    CHECK(last_port == 43 && mod_sends >= 2 && last_from == 0x5040 + 2 && last_len == 27 && last_body[0] == 0 && last_body[3] == 0x20 && last_body[4] == 0);
    CHECK(s[11] == CBD_DPM || s[11] == CBD_WDA);
    /* the modem's DPM answer (result 0): the next request is WDA Set Data Format, on the WDA client's own port */
    {
        uint8_t a2[32];
        memset(a2, 0, sizeof a2);
        a2[0] = 2; a2[1] = last_body[1]; a2[2] = last_body[2]; a2[3] = 0x20; a2[4] = 0; a2[5] = 7;
        a2[7] = 2; a2[8] = 4; a2[9] = 0; a2[10] = 0; a2[11] = 0; a2[12] = 0;
        client.data(client_context, last_from, 1, 1, a2, 14);
    }
    for (int i = 0; i < 4000 && last_port != 44; i++) usleep(500);
    CHECK(last_port == 44 && mod_sends >= 3 && last_body[0] == 0 && last_body[3] == 0x20 && last_body[4] == 0);
    printf("PASS bridge_flow 1\n");
    return 0;
}
