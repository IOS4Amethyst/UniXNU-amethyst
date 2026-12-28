/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host test of the UART.SK front end's states: starts, stops, clients and waiters that overlap, and the byte path through both FIFOs. One thread;
 * a sleep runs the other side (test_sleep). It cannot show true races, lock order in the kernel, or Skywalk's own behaviour. */
#include "stub.h"
#include "../../../drivers/QcaBluetooth/src/qbt_transport.c"
#undef printf

static unsigned checks;
#define CHECK(x) do {++checks; if (!(x)) {fprintf(stderr, "bt_transport.c:%d: %s\n", __LINE__, #x); exit(1);}} while (0)
int (*test_sleep)(void *);
struct test_object {int kind; uint8_t bytes[4096]; uint32_t length; bool ready;};
static struct test_object objects[8], slots[4];
static kern_ctl_ref const kCtl = &objects[0];
static struct kern_ctl_reg reg;
static struct kern_nexus_provider_init provider;
static unsigned registers, notified, powers, wakes, pools, controllers;
static int powerError;
errno_t ctl_register(struct kern_ctl_reg *r, kern_ctl_ref *out) {reg = *r; *out = kCtl; ++registers; return 0;}
errno_t kern_nexus_controller_create(nexus_controller_t *o) {*o = &objects[1]; ++controllers; return 0;}
void kern_nexus_controller_destroy(nexus_controller_t c) {(void)c; --controllers;}
errno_t kern_nexus_get_default_domain_provider(int t, uuid_t *u) {(void)t; memset(u, 1, 16); return 0;}
errno_t kern_nexus_attr_create(nexus_attr_t *a) {*a = &objects[2]; return 0;}
errno_t kern_nexus_attr_set(nexus_attr_t a, int k, uint64_t v) {(void)a; (void)k; (void)v; return 0;}
void kern_nexus_attr_destroy(nexus_attr_t a) {(void)a;}
errno_t kern_nexus_controller_register_provider(nexus_controller_t c, const uuid_t d, const uint8_t *n, struct kern_nexus_provider_init *i, uint32_t s,
                                                nexus_attr_t a, uuid_t *u) {(void)c; (void)d; (void)n; (void)s; (void)a; provider = *i; memset(u, 2, 16); return 0;}
errno_t kern_nexus_controller_deregister_provider(nexus_controller_t c, const uuid_t u) {(void)c; (void)u; return 0;}
errno_t kern_nexus_controller_alloc_provider_instance(nexus_controller_t c, const uuid_t p, void *a, void *b, uuid_t *u, struct kern_nexus_init *i)
{(void)c; (void)p; (void)a; (void)b; (void)i; memset(u, 3, 16); return 0;}
errno_t kern_nexus_controller_free_provider_instance(nexus_controller_t c, const uuid_t u) {(void)c; (void)u; return 0;}
errno_t kern_nexus_controller_bind_provider_instance(nexus_controller_t c, const uuid_t u, nexus_port_t *p, int pid, void *a, void *b, uint32_t n, uint32_t f)
{(void)c; (void)u; (void)p; (void)a; (void)b; (void)n; (void)f; return pid == 77 ? 0 : EPERM;}
errno_t kern_pbufpool_create(struct kern_pbufpool_init *i, kern_pbufpool_t *p, void *x) {(void)i; (void)x; *p = &objects[3]; ++pools; return 0;}
void kern_pbufpool_destroy(kern_pbufpool_t p) {(void)p; --pools;}
static struct test_object packet;
errno_t kern_pbufpool_alloc_nosleep(kern_pbufpool_t p, uint32_t n, kern_packet_t *o) {(void)p; (void)n; memset(&packet, 0, sizeof packet); *o = (kern_packet_t)&packet; return 0;}
void kern_pbufpool_free(kern_pbufpool_t p, kern_packet_t k) {(void)p; (void)k;}
errno_t kern_nexus_get_pbufpool(kern_nexus_t n, kern_pbufpool_t *t, kern_pbufpool_t *r) {(void)n; (void)t; *r = &objects[3]; return 0;}
errno_t kern_channel_notify(kern_channel_ring_t r, uint32_t f) {(void)r; (void)f; assert(!bt_sk_lock.held); ++notified; return 0;}
errno_t kern_channel_reclaim(kern_channel_ring_t r) {(void)r; return 0;}
kern_channel_slot_t kern_channel_get_next_slot(kern_channel_ring_t r, kern_channel_slot_t s, void *x)
{(void)r; (void)x; const unsigned i = s ? (unsigned)(s - slots) + 1 : 0; return i < 4 && slots[i].ready ? &slots[i] : NULL;}
void kern_channel_advance_slot(kern_channel_ring_t r, kern_channel_slot_t s) {(void)r; for (struct test_object *p = slots; p <= s; ++p) p->ready = false;}
kern_packet_t kern_channel_slot_get_packet(kern_channel_ring_t r, kern_channel_slot_t s) {(void)r; return (kern_packet_t)s;}
errno_t kern_channel_slot_attach_packet(kern_channel_ring_t r, kern_channel_slot_t s, kern_packet_t k)
{(void)r; const struct test_object *p = (const void *)k; memcpy(s->bytes, p->bytes, p->length); s->length = p->length; return 0;}
kern_buflet_t kern_packet_get_next_buflet(kern_packet_t p, kern_buflet_t b) {(void)b; return (kern_buflet_t)p;}
uint32_t kern_packet_get_data_length(kern_packet_t p) {return ((struct test_object *)p)->length;}
void kern_packet_clear_flow_uuid(kern_packet_t p) {(void)p;}
errno_t kern_packet_finalize(kern_packet_t p) {(void)p; return 0;}
void *kern_buflet_get_data_address(kern_buflet_t b) {return b->bytes;}
uint32_t kern_buflet_get_data_offset(kern_buflet_t b) {(void)b; return 0;}
uint32_t kern_buflet_get_data_limit(kern_buflet_t b) {return sizeof b->bytes;}
errno_t kern_buflet_set_data_offset(kern_buflet_t b, uint32_t n) {(void)b; (void)n; return 0;}
errno_t kern_buflet_set_data_length(kern_buflet_t b, uint32_t n) {b->length = n; return 0;}

static void ownerWake(void *c) {(void)c; ++wakes;}
static int ownerPower(void *c, bool on) {(void)c; assert(on); if (powerError) return powerError; ++powers; return 0;}
static int readInt(int (*handler) SYSCTL_HANDLER_ARGS, int *value)
{
    struct sysctl_req q = {NULL, value};
    return handler(NULL, NULL, 0, &q);
}
static errno_t client(void) {struct sockaddr_ctl a = {5}; void *info; return reg.ctl_connect(kCtl, &a, &info);}
static void leave(void) {CHECK(!reg.ctl_disconnect(kCtl, 5, NULL));}
static kern_channel_ring_t const kTx = &objects[4], kRx = &objects[5];
static kern_nexus_t const kNexus = &objects[6];
static void channel(void)
{
    uint32_t spec[3] = {2048, 16, 16};
    CHECK(!reg.ctl_setopt(kCtl, 5, NULL, (int)0x800c5414u, spec, 12));
    CHECK(!provider.nxpi_ring_init(NULL, kNexus, NULL, kTx, 1, NULL) && !provider.nxpi_ring_init(NULL, kNexus, NULL, kRx, 0, NULL));
    CHECK(!provider.nxpi_connected(NULL, kNexus, NULL));
}
static void channelGone(void)
{
    provider.nxpi_pre_disconnect(NULL, kNexus, NULL);
    provider.nxpi_ring_fini(NULL, kNexus, kTx);
    provider.nxpi_ring_fini(NULL, kNexus, kRx);
}
static int second = -1, secondError;
static int startGood(void *e) {(void)e; qbt_transport_power_result(true, 0, "label", 3200000); return 0;}
static int startBad(void *e) {(void)e; qbt_transport_power_result(true, ETIMEDOUT, "", 0); return 0;}
/* The stop that was running when the start was asked for ends first; a second reader arrives; then the start ends. */
static int stopThenStart(void *e)
{
    (void)e;
    CHECK(bt_sk.power_pending && bt_sk.boot == -1);
    qbt_transport_power_result(false, 0, "", 0);
    CHECK(bt_sk.power_pending && bt_sk.boot == -1);
    const unsigned before = powers;
    test_sleep = startGood;
    secondError = readInt(test_sysctl_qbt_power_on, &second);
    CHECK(powers == before);
    return 0;
}

int main(void)
{
    int v = -7;
    /* Nobody owns the UART yet. */
    CHECK(readInt(test_sysctl_qbt_power_on, &v) == EBUSY && !qbt_transport_active());
    const struct qbt_transport_ops ops = {NULL, ownerWake, ownerPower};
    CHECK(!qbt_transport_init(&ops) && qbt_transport_init(&ops) == EALREADY);
    /* Asked before the controller is up: waits, times out, and the next reader still waits for the same start. */
    CHECK(readInt(test_sysctl_qbt_power_on, &v) == EWOULDBLOCK && powers == 1 && bt_sk.starting);
    CHECK(readInt(test_sysctl_qbt_boot, &v) == EWOULDBLOCK);
    test_sleep = startGood;
    CHECK(!readInt(test_sysctl_qbt_power_on, &v) && !v && powers == 1 && registers == 1 && !bt_sk.starting);
    CHECK(!readInt(test_sysctl_qbt_boot, &v) && !v && !strcmp(test_sysctl_qbt_firmware, "label"));
    test_sleep = NULL;

    /* A client, its line settings and bytes both ways. */
    CHECK(!client() && client() == EBUSY && powers == 1 && !qbt_transport_active() && !qbt_transport_release());
    channel();
    CHECK(qbt_transport_active() && controllers == 1 && pools == 1 && !qbt_transport_release());
    struct bt_termios64 line;
    size_t n = sizeof line;
    CHECK(!reg.ctl_getopt(kCtl, 5, NULL, 0x40487413, &line, &n) && line.ospeed == 3200000);
    CHECK(!reg.ctl_setopt(kCtl, 5, NULL, (int)0x80487414u, &line, sizeof line));
    line.ospeed = 115200;
    CHECK(reg.ctl_setopt(kCtl, 5, NULL, (int)0x80487414u, &line, sizeof line) == EINVAL);
    static uint8_t in[BT_SK_FIFO + 100], out[BT_SK_FIFO + 100];
    uint32_t sent = 0, taken = 0;
    for (unsigned round = 0; round < 400; ++round) {
        for (unsigned i = 0; i < 4; ++i) {
            slots[i].ready = true;
            slots[i].length = 1 + (round * 37 + i * 501) % 2048;
            for (unsigned k = 0; k < slots[i].length; ++k) slots[i].bytes[k] = (uint8_t)(sent + k);
            sent += slots[i].length;
        }
        while (slots[3].ready || bt_sk.tx_len) {
            CHECK(!provider.nxpi_sync_tx(NULL, kNexus, kTx, 0));
            const uint32_t got = qbt_transport_tx_take(out, 1 + round * 13 % 2048);
            for (unsigned k = 0; k < got; ++k) CHECK(out[k] == (uint8_t)(taken + k));
            taken += got;
        }
    }
    CHECK(sent == taken);
    memset(in, 0x5a, sizeof in);
    CHECK(qbt_transport_receive(in, sizeof in) == BT_SK_FIFO && !qbt_transport_receive(in, 1));   // back-pressure, nothing lost
    for (unsigned i = 0; i < 4; ++i) slots[i].ready = true;
    CHECK(!provider.nxpi_sync_rx(NULL, kNexus, kRx, 0) && !bt_sk.rx_len && slots[3].length == 2048 && slots[0].bytes[7] == 0x5a);

    /* The chip fails under the client: it sees the error, and is woken for it. */
    notified = 0;
    qbt_transport_power_result(false, EIO, "", 0);
    CHECK(notified == 2 && !qbt_transport_active() && provider.nxpi_sync_tx(NULL, kNexus, kTx, 0) == EIO);
    CHECK(qbt_transport_receive(in, 10) == 10);   // discarded, so the UART never blocks on it
    /* bluetoothd's order: the control socket first, the channel later. */
    leave();
    channelGone();
    CHECK(!controllers && !pools && !bt_sk.closing);

    /* A new client starts it again, is told to wait, and is woken when it is up. */
    CHECK(!client() && powers == 2 && bt_sk.boot == -1);
    channel();
    CHECK(provider.nxpi_sync_tx(NULL, kNexus, kTx, 0) == EAGAIN && !qbt_transport_release());
    notified = 0;
    qbt_transport_power_result(true, 0, "label", 3200000);
    CHECK(notified == 2 && qbt_transport_active() && registers == 1);

    /* The last client leaves; the stop is claimed; a client that arrives before it ends gets a start, not a dying controller. */
    channelGone();
    CHECK(qbt_transport_release() && bt_sk.boot == ENETDOWN);
    leave();
    CHECK(!client() && powers == 3 && bt_sk.boot == -1);
    qbt_transport_power_result(false, 0, "", 0);
    CHECK(bt_sk.boot == -1 && bt_sk.starting);
    qbt_transport_power_result(true, 0, "label", 3200000);
    CHECK(!bt_sk.boot);
    leave();

    /* The same for BlueTool, with a second reader. */
    CHECK(qbt_transport_release());
    test_sleep = stopThenStart;
    CHECK(!readInt(test_sysctl_qbt_power_on, &v) && !v && !second && !secondError && powers == 4);
    /* Running already: the owner is asked and says yes. A running start is never cut off by a stop. */
    test_sleep = startGood;
    CHECK(!readInt(test_sysctl_qbt_power_on, &v) && !v && powers == 5);
    lck_mtx_lock(&bt_sk_lock);
    CHECK(!bt_sk_start_locked());
    lck_mtx_unlock(&bt_sk_lock);
    CHECK(!qbt_transport_release());
    qbt_transport_power_result(true, 0, "label", 3200000);
    /* A start that fails reaches the reader; so does an owner that gave up. */
    CHECK(qbt_transport_release());
    test_sleep = startBad;
    CHECK(!readInt(test_sysctl_qbt_power_on, &v) && v == ETIMEDOUT && bt_sk.boot == ETIMEDOUT);
    powerError = ENXIO;
    CHECK(readInt(test_sysctl_qbt_power_on, &v) == ENXIO && !bt_sk.power_pending && !bt_sk.starting && bt_sk.boot == ETIMEDOUT);
    CHECK(!bt_sk.busy && !bt_sk_lock.held);
    CHECK(qbt_transport_status[0] == ETIMEDOUT && !qbt_transport_status[1] && qbt_transport_status[2] == 3 && !qbt_transport_status[3]);
    printf("PASS: UART.SK states, %u checks (one thread)\n", checks);
    free(bt_sk.rx);
    return 0;
}
