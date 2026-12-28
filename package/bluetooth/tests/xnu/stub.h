/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The few kernel names drivers/QcaBluetooth/src/qbt_transport.c needs, for the single-threaded host test tests/bt_transport.c. A sleep runs the
 * test's hook in place of the other thread; the lock only checks that it is taken and dropped in turn. */
#pragma once
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#define __unused __attribute__((unused))
#define printf(...) ((void)0)
#undef ENETDOWN
#define ENETDOWN 50
#define MIN(a, b) ((a) < (b) ? (a) : (b))
typedef int errno_t;
typedef int boolean_t;
typedef unsigned char uuid_t[16];
typedef uint32_t nexus_port_t;
typedef struct test_object *kern_ctl_ref, *kern_nexus_t, *nexus_controller_t, *nexus_attr_t, *kern_pbufpool_t, *kern_channel_ring_t, *kern_channel_t,
    *kern_nexus_provider_t, *kern_channel_slot_t, *mbuf_t, *proc_t, *kern_buflet_t;
typedef uint64_t kern_packet_t;
typedef struct {bool held;} test_lock;
#define LCK_GRP_DECLARE(name, text) int name __attribute__((unused))
#define LCK_MTX_DECLARE(name, group) test_lock name
static inline void lck_mtx_lock(test_lock *l) {assert(!l->held); l->held = true;}
static inline void lck_mtx_unlock(test_lock *l) {assert(l->held); l->held = false;}
extern int (*test_sleep)(void *);
#define PZERO 22
#define PCATCH 0x100
static inline int msleep(void *event, test_lock *l, int priority, const char *name, struct timespec *timeout)
{
    (void)priority; (void)name; (void)timeout;
    lck_mtx_unlock(l);
    int e = test_sleep ? test_sleep(event) : EWOULDBLOCK;
    lck_mtx_lock(l);
    return e;
}
static inline void wakeup(void *event) {(void)event;}
#define Z_WAITOK 0
#define Z_ZERO 0
static inline void *kalloc_data(size_t n, int flags) {(void)flags; return calloc(1, n);}
static inline size_t test_strlcpy(char *d, const char *s, size_t n) {snprintf(d, n, "%s", s); return strlen(s);}
#define strlcpy test_strlcpy
static inline void uuid_clear(uuid_t u) {memset(u, 0, 16);}
static inline void uuid_copy(uuid_t d, const uuid_t s) {memcpy(d, s, 16);}
static inline bool uuid_is_null(const uuid_t u) {for (int i = 0; i < 16; ++i) if (u[i]) return false; return true;}
static inline proc_t current_proc(void) {return NULL;}
static inline int proc_pid(proc_t p) {(void)p; return 77;}
static inline void mbuf_freem(mbuf_t m) {(void)m;}
/* sysctl */
struct sysctl_req {const void *newptr; void *oldptr;};
#define SYSCTL_HANDLER_ARGS (void *oidp, void *arg1, int arg2, struct sysctl_req *req)
#define SYSCTL_OUT(req, p, n) (memcpy((req)->oldptr, (p), (n)), 0)
#define SYSCTL_PROC(parent, number, name, flags, a, b, handler, format, text) int (*test_sysctl_##name) SYSCTL_HANDLER_ARGS = handler
#define SYSCTL_STRING(parent, number, name, flags, p, n, text) const char *test_sysctl_##name = p
/* kernel control */
struct sockaddr_ctl {uint32_t sc_unit;};
struct kern_ctl_reg {
    char ctl_name[96]; uint32_t ctl_flags;
    errno_t (*ctl_connect)(kern_ctl_ref, struct sockaddr_ctl *, void **); errno_t (*ctl_disconnect)(kern_ctl_ref, uint32_t, void *);
    errno_t (*ctl_send)(kern_ctl_ref, uint32_t, void *, mbuf_t, int); errno_t (*ctl_setopt)(kern_ctl_ref, uint32_t, void *, int, void *, size_t);
    errno_t (*ctl_getopt)(kern_ctl_ref, uint32_t, void *, int, void *, size_t *);
};
#define CTL_FLAG_REG_SOCK_STREAM 4
errno_t ctl_register(struct kern_ctl_reg *, kern_ctl_ref *);
/* Skywalk */
struct kern_nexus_provider_init {
    uint32_t nxpi_version, nxpi_flags;
    errno_t (*nxpi_pre_connect)(kern_nexus_provider_t, proc_t, kern_nexus_t, nexus_port_t, kern_channel_t, void **);
    errno_t (*nxpi_connected)(kern_nexus_provider_t, kern_nexus_t, kern_channel_t);
    void (*nxpi_pre_disconnect)(kern_nexus_provider_t, kern_nexus_t, kern_channel_t);
    void (*nxpi_disconnected)(kern_nexus_provider_t, kern_nexus_t, kern_channel_t);
    errno_t (*nxpi_ring_init)(kern_nexus_provider_t, kern_nexus_t, kern_channel_t, kern_channel_ring_t, boolean_t, void **);
    void (*nxpi_ring_fini)(kern_nexus_provider_t, kern_nexus_t, kern_channel_ring_t);
    errno_t (*nxpi_sync_tx)(kern_nexus_provider_t, kern_nexus_t, kern_channel_ring_t, uint32_t);
    errno_t (*nxpi_sync_rx)(kern_nexus_provider_t, kern_nexus_t, kern_channel_ring_t, uint32_t);
};
struct kern_pbufpool_init {uint32_t kbi_version, kbi_flags, kbi_packets, kbi_bufsize, kbi_max_frags; char kbi_name[64];};
struct kern_nexus_init {uint32_t nxi_version; kern_pbufpool_t nxi_tx_pbufpool;};
enum {KERN_NEXUS_DOMAIN_PROVIDER_CURRENT_VERSION, NXPIF_VIRTUAL_DEVICE, KERN_PBUFPOOL_CURRENT_VERSION, KBIF_VIRTUAL_DEVICE, KBIF_QUANTUM = 0,
      KERN_NEXUS_CURRENT_VERSION = 0, NEXUS_PORT_KERNEL_PIPE_CLIENT = 0, NEXUS_BIND_PID, NEXUS_TYPE_KERNEL_PIPE,
      NEXUS_ATTR_SLOT_BUF_SIZE, NEXUS_ATTR_TX_SLOTS, NEXUS_ATTR_RX_SLOTS};
errno_t kern_nexus_controller_create(nexus_controller_t *);
void kern_nexus_controller_destroy(nexus_controller_t);
errno_t kern_nexus_get_default_domain_provider(int, uuid_t *);
errno_t kern_nexus_attr_create(nexus_attr_t *);
errno_t kern_nexus_attr_set(nexus_attr_t, int, uint64_t);
void kern_nexus_attr_destroy(nexus_attr_t);
errno_t kern_nexus_controller_register_provider(nexus_controller_t, const uuid_t, const uint8_t *, struct kern_nexus_provider_init *, uint32_t,
                                                nexus_attr_t, uuid_t *);
errno_t kern_nexus_controller_deregister_provider(nexus_controller_t, const uuid_t);
errno_t kern_nexus_controller_alloc_provider_instance(nexus_controller_t, const uuid_t, void *, void *, uuid_t *, struct kern_nexus_init *);
errno_t kern_nexus_controller_free_provider_instance(nexus_controller_t, const uuid_t);
errno_t kern_nexus_controller_bind_provider_instance(nexus_controller_t, const uuid_t, nexus_port_t *, int, void *, void *, uint32_t, uint32_t);
errno_t kern_pbufpool_create(struct kern_pbufpool_init *, kern_pbufpool_t *, void *);
void kern_pbufpool_destroy(kern_pbufpool_t);
errno_t kern_pbufpool_alloc_nosleep(kern_pbufpool_t, uint32_t, kern_packet_t *);
void kern_pbufpool_free(kern_pbufpool_t, kern_packet_t);
errno_t kern_nexus_get_pbufpool(kern_nexus_t, kern_pbufpool_t *, kern_pbufpool_t *);
errno_t kern_channel_notify(kern_channel_ring_t, uint32_t);
errno_t kern_channel_reclaim(kern_channel_ring_t);
kern_channel_slot_t kern_channel_get_next_slot(kern_channel_ring_t, kern_channel_slot_t, void *);
void kern_channel_advance_slot(kern_channel_ring_t, kern_channel_slot_t);
kern_packet_t kern_channel_slot_get_packet(kern_channel_ring_t, kern_channel_slot_t);
errno_t kern_channel_slot_attach_packet(kern_channel_ring_t, kern_channel_slot_t, kern_packet_t);
kern_buflet_t kern_packet_get_next_buflet(kern_packet_t, kern_buflet_t);
uint32_t kern_packet_get_data_length(kern_packet_t);
void kern_packet_clear_flow_uuid(kern_packet_t);
errno_t kern_packet_finalize(kern_packet_t);
void *kern_buflet_get_data_address(kern_buflet_t);
uint32_t kern_buflet_get_data_offset(kern_buflet_t);
uint32_t kern_buflet_get_data_limit(kern_buflet_t);
errno_t kern_buflet_set_data_offset(kern_buflet_t, uint32_t);
errno_t kern_buflet_set_data_length(kern_buflet_t, uint32_t);
