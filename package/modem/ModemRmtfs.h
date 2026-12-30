/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* RMTFS (QMI service 14, version 1), served from the RAM copy (ModemEfs.h). It holds pointers to that copy and to the shared buffer and
 * nothing else: no storage handle, callback or path. The message layout follows marble's working server (MarbleModem.cpp handleRmtfs) and
 * linux-msm/rmtfs. A request is checked completely before a byte moves. */
#ifndef AMETHYST_MODEM_RMTFS_H
#define AMETHYST_MODEM_RMTFS_H
#include "ModemEfs.h"
#ifdef __cplusplus
extern "C" {
#endif
#define MODEM_RMTFS_SERVICE 14u
#define MODEM_RMTFS_INSTANCE 1u      /* version 1, instance 0, as announced */
#define MODEM_RMTFS_ANSWER 64u

typedef struct {
    ModemEfs *efs;
    volatile uint8_t *shared;   /* the buffer the modem sees, mapped here */
    uint32_t shared_pa, shared_size;
    uint32_t node;              /* the only node served */
    uint8_t open[MODEM_EFS_FILES];
    uint32_t requests, opens, reads, writes, refused;
    uint64_t read_bytes, written_bytes;
} ModemRmtfs;

/* 0, or -1 when the copy is not complete or the buffer is not usable: then nothing is served. */
int modem_rmtfs_init(ModemRmtfs *r, ModemEfs *efs, volatile uint8_t *shared, uint32_t shared_pa, uint32_t shared_size, uint32_t node);
/* One request from node; returns the answer's length in out (at least MODEM_RMTFS_ANSWER bytes), 0 when there is nothing to answer. */
uint32_t modem_rmtfs_serve(ModemRmtfs *r, uint32_t node, const uint8_t *request, uint32_t length, uint8_t *out, uint32_t capacity);
#ifdef __cplusplus
}
#endif
#endif
