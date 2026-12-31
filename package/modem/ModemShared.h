/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* What one thread owns for everybody (package/wifi/AmethystWpssRemote.cpp): the IPCC interrupt, the AOSS mailbox, RPMh TCS 1 and SMEM
 * allocation. Another thread's call is posted there, run between that thread's own events, and waited for: at most 3 s until it begins, then
 * at most about 2 s. May sleep: not for interrupt context (except amethyst_shared_ring). Negative results: -11 the owner is not up,
 * -60 no answer in time, -2 no such name, -22 bad argument. TCS 0 (AsteroidsWifi.cpp) and TCS 2 (touch) stay with their owners. */
#ifndef AMETHYST_MODEM_SHARED_H
#define AMETHYST_MODEM_SHARED_H
#include <stdbool.h>
#include <stdint.h>
#include "ModemCore.h"
#include "QcomSmem.h"
#ifdef __cplusplus
extern "C" {
#endif
#define SHARED_IPCC_MODEM 2u    /* dt-bindings/soc/qcom,ipcc.h IPCC_CLIENT_MPSS; volcano.dtsi smp2p-modem and glink mboxes */
enum {SharedClientWpss = 0, SharedClientModem = 1, SharedClientIpa = 2};
enum {SharedOpRails = 1, SharedOpBcm = 2, SharedOpAoss = 3, SharedOpSmem = 4};

int amethyst_shared_ready(void);   /* 1 usable, 0 not yet, -1 failed */
/* This client's wish for one or two ARC rails (cmd-db names, RPMh level values, 0 drops it); the highest wish of all clients is sent. */
int amethyst_shared_rails(uint32_t client, const char *a, uint32_t level_a, const char *b_or_null, uint32_t level_b);
int amethyst_shared_bcm(const char *name, uint32_t value);   /* a bus clock resource, its raw command word; one user per name */
/* The media bus (MM1) has several users: on while at least one client wants it. */
int amethyst_shared_mm1(uint32_t client, bool on);
int amethyst_shared_aoss(const char *message);
int amethyst_shared_smem_alloc(const QcomSmemPartition *part, uint16_t item, uint32_t bytes);   /* 0 also when it exists */
const QcomSmem *amethyst_shared_smem(void);
/* A secure world call (x2..x5 = a..d), made on the caller's thread under one lock with the owner's own calls. 0 when x0 and x1 are 0. */
int amethyst_shared_scm(uint32_t service, uint32_t command, uint32_t arginfo, uint64_t a, uint64_t b, uint64_t c, uint64_t d, int64_t *x0,
                        uint64_t *x1);
void amethyst_shared_ring(uint32_t client, uint32_t signal);
void amethyst_shared_doorbell(uint32_t client, uint32_t signal, int on);
#ifdef __cplusplus
}
#endif
#endif
