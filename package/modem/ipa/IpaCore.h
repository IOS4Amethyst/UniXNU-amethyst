/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The IPA bring-up and data path over register callbacks, so that it runs against fake registers on the host. One thread at a time. */
#ifndef AMETHYST_IPA_CORE_H
#define AMETHYST_IPA_CORE_H
#include "AmethystIpa.h"
#include "AmethystIpaSmmu.h"
#include "AmethystIpaTables.h"
#include "upstream/ArmSmmu4KProgram.h"
#include "upstream/QcomIpaConfig.h"
#include "upstream/QcomIpaRule.h"
#ifdef __cplusplus
extern "C" {
#endif
enum { AipaWinSmmu, AipaWinGsi, AipaWinReg }; /* AipaWinReg: registers, then SRAM at AIPA_REG_SIZE */
enum { AIPA_TX_SLOTS = 8, AIPA_RX_SLOTS = 16, AIPA_TX_STRIDE = 2048, AIPA_RX_STRIDE = 65536, AIPA_RX_BYTES = 65535, AIPA_MTU = 1500,
       AIPA_ARENA = AIPA_AT_RX + AIPA_RX_SLOTS * AIPA_RX_STRIDE, AIPA_PAGE_TABLES = 16, AIPA_DMA_BYTES = AIPA_ARENA + AIPA_PAGE_TABLES * 4096 };
struct aipa_ops {
    void *context;
    uint32_t (*read)(void *, unsigned window, uint32_t at);
    void (*write)(void *, unsigned window, uint32_t at, uint32_t value); /* ordered after earlier memory writes, complete on return */
    uint64_t (*read64)(void *, unsigned window, uint32_t at);
    void (*write64)(void *, unsigned window, uint32_t at, uint64_t value);
    void (*sync)(void *, void *at, size_t bytes); /* clean and invalidate to the point of coherency */
    void (*sleep_ms)(void *, unsigned);
    uint32_t (*now_ms)(void *);
    /* One QMI message from our client port (host 0) or our service port (host 1). 0 when queued. */
    int (*send)(void *, int host, uint32_t port, const uint8_t *body, uint32_t bytes);
};
/* Errors besides AipaSmmu*: */
enum { AipaTimeout = -60, AipaHardware = -5, AipaRefused = -16, AipaArgument = -22, AipaUnsupported = -45, AipaNotReady = -19 };
enum { AipaBadFrames = 6, AipaBadHeader = 1, AipaBadPacket = 2, AipaBadTail = 3 };
struct aipa {
    struct aipa_ops ops;
    uint8_t *arena;             /* AIPA_DMA_BYTES, physically contiguous; kept for good once stream 0x4a0 is routed */
    uint64_t arena_pa;
    volatile uint32_t *smem;    /* item 497 */
    uint32_t smem_pa;
    int stage, error;           /* last step done; negative error of the step after it */
    uint32_t detail[3];         /* place, wanted, found of a failed check */
    uint32_t flavor, shared;
    struct aipa_smmu_domain domain;
    ArmSmmu4KConfig table_config;
    ArmSmmu4KResult table_result;
    ArmSmmu4KContextConfig bank_config;
    struct aipa_ring ring[AipaRings];
    /* QMI */
    struct ci_handshake shake;
    uint32_t modem_port, subscriber, sent_ms, attempts, published, notified, bad_messages;
    uint16_t transaction;
    int configured;
    struct MarbleFilterCache filters;
    unsigned used[4];
    /* data */
    int open;
    uint64_t tx_head, tx_tail, rx_head, rx_tail;
    uint32_t tx_since, checked_ms, rx_packets, rx_bad, rx_empty;
    /* The first frames thrown away: [0] the QMAP header, [1] bytes left in the buffer << 16 | the next two bytes, [2] the two after
     * those << 16 | an IPv4 packet's protocol << 8 | why (AipaBad*). Headers and lengths only: no address, no contents. */
    uint32_t bad_frame[AipaBadFrames][3];
    AmethystIpaReceive receive;
    void *receive_context;
};
/* Steps 4 to 7. aipa_start runs those up to limit; the caller has set ops, arena, arena_pa, smem, smem_pa and done steps 2 and 3. */
/* It goes on after the last step done. Step AipaSmmu claims a stream-match slot: the caller holds the SMMU table's lock around that step
 * (a call with limit AipaSmmu), and drops it before the later ones. */
int aipa_start(struct aipa *a, int limit);
int aipa_identify(struct aipa *a);  /* step 2's reads: flavor and SRAM size; needs the clock */
/* Step 8. The modem's IPA service (0x31, version 1, instance 2): its port, or 0 when it is gone. */
void aipa_modem_port(struct aipa *a, uint32_t port);
void aipa_from_service(struct aipa *a, uint32_t port, const uint8_t *body, uint32_t bytes); /* to our client port */
void aipa_to_host(struct aipa *a, uint32_t port, const uint8_t *body, uint32_t bytes);      /* a request to our service */
/* Retries, rule installation, step 9 and the rings. Every few ms. Returns the error that stopped the driver, else 0. */
int aipa_poll(struct aipa *a, int limit);
int aipa_send(struct aipa *a, uint32_t mux, const uint8_t *ip, uint32_t bytes);
#ifdef __cplusplus
}
#endif
#endif
