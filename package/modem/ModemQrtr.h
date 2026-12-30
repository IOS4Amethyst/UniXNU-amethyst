/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The IPC router towards the modem (QRTR version 1 headers), sized for it: packets up to an IPCRTR intent (0x4400) and a list for all the
 * services the modem announces. The board's QcomQrtr.c, made for the DSPs, builds packets of at most 512 bytes and keeps 32 services. The
 * RESUME_TX form (the receiver's own node and port in the body, back along the data's route) is marble's and Linux af_qrtr.c's. */
#ifndef AMETHYST_MODEM_QRTR_H
#define AMETHYST_MODEM_QRTR_H
#include <stdint.h>
#include "QcomQrtr.h"   /* packet types, QMI and service locator helpers */
#ifdef __cplusplus
extern "C" {
#endif
#define MODEM_QRTR_NODE 1u            /* ours, as every Linux and UniXNU port */
#define MODEM_QRTR_MAX_PACKET 0x4400u
#define MODEM_QRTR_SERVICES 96u
#define MODEM_QRTR_PUBLISHED 12u

typedef struct ModemQrtr ModemQrtr;
typedef struct {
    void *context;
    /* One packet: header (32 bytes) and body, to be copied. 0 when queued. */
    int (*send)(void *context, const uint8_t header[QCOM_QRTR_HEADER], const void *body, uint32_t length);
    void (*data)(void *context, uint32_t port, uint32_t node, uint32_t from, const uint8_t *body, uint32_t length);
    void (*service)(void *context, uint32_t service, uint32_t instance, uint32_t node, uint32_t port, int up);
} ModemQrtrOps;
struct ModemQrtr {
    ModemQrtrOps ops;
    uint32_t remote;                  /* the modem's node; broadcast until its hello */
    uint8_t up, hello_sent, hello_received;
    struct {uint32_t service, instance, node, port;} server[MODEM_QRTR_SERVICES];
    uint32_t servers;
    struct {uint32_t service, instance, port;} published[MODEM_QRTR_PUBLISHED];
    uint32_t published_count;
    uint32_t rx, rx_bad, tx, tx_refused, resumes, services_dropped;
};
void modem_qrtr_init(ModemQrtr *q, const ModemQrtrOps *ops);
/* The IPCRTR channel opened (says hello) or closed (forgets the services, reporting each as gone). */
void modem_qrtr_link(ModemQrtr *q, int up);
/* One of our services; announced after the modem's hello, or at once when that has been. -1: no room or a bad port. */
int modem_qrtr_publish(ModemQrtr *q, uint32_t service, uint32_t instance, uint32_t port);
int modem_qrtr_send(ModemQrtr *q, uint32_t from, uint32_t node, uint32_t port, const void *body, uint32_t length);
int modem_qrtr_close_port(ModemQrtr *q, uint32_t port);   /* DEL_CLIENT */
void modem_qrtr_receive(ModemQrtr *q, const uint8_t *packet, uint32_t length);
/* The service at node:port, 0 when it is not in the list. */
uint32_t modem_qrtr_service_at(const ModemQrtr *q, uint32_t node, uint32_t port);
#ifdef __cplusplus
}
#endif
#endif
