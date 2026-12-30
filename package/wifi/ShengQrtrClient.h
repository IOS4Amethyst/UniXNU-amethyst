/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* One client of the services the audio DSP announces on its packet router (ShengQrtr.c): the sensors (sensors/AmethystSensors.cpp). */
#ifndef SHENG_QRTR_CLIENT_H
#define SHENG_QRTR_CLIENT_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
/* connections ports of ours. Both callbacks run on the DSP's thread: copy and wake. changed: a packet came in that was not data (a service came
 * or went, a new link). Call once, at any time. */
void sheng_qrtr_client(uint32_t connections, void (*receive)(void *context, uint32_t connection, uint32_t node, uint32_t from, const uint8_t *data,
                                                             uint32_t length), void (*changed)(void *context), void *context);
/* 0 queued, -1 not now (no link, queue full, too long). */
int sheng_qrtr_send(uint32_t connection, uint32_t node, uint32_t port, const uint8_t *data, uint32_t length);
/* 1 and its address when the DSP has the service; links counts the router's starts. */
int sheng_qrtr_find(uint32_t service, uint32_t *node, uint32_t *port, uint32_t *instance, uint32_t *links);
#ifdef __cplusplus
}
#endif
#endif
