/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* What the modem driver (AmethystModem.cpp) offers to the IPA driver and to the telephony bridge. C interface, no QMI knowledge in it.
 *
 * Off unless /chosen amethyst-modem (u32) is set; every call then returns -19. A client registers once, at any time, before or after the
 * modem starts, and learns the present state through its callbacks. Callbacks run on the modem's thread with its link lock held: be short,
 * do not sleep, do not take a lock that is held around a call into this header. amethyst_modem_send and _publish may be used in them.
 *
 * No client can turn the radio on (only /chosen amethyst-modem-radio does): a DMS Set Operating Mode (0x2e) for anything but low power is
 * refused with -1. There is no call here to storage or to the EFS copy. How it all fits together: README.md. */
#ifndef AMETHYST_MODEM_H
#define AMETHYST_MODEM_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define AMETHYST_MODEM_CLIENTS 4u
#define AMETHYST_MODEM_PORTS 64u           /* local QRTR ports of one client: base .. base + 63 */
#define AMETHYST_MODEM_MAX_SEND 8000u      /* one QMI message; the GLINK send FIFO takes no more at once */

typedef struct {
    void (*link)(void *context, int up);   /* the IPC router towards the modem; 0 also when the modem died: all peers are gone */
    void (*service)(void *context, uint32_t service, uint32_t instance, uint32_t node, uint32_t port, int up);   /* each QMI service */
    void (*data)(void *context, uint32_t port, uint32_t node, uint32_t from, const uint8_t *body, uint32_t length);  /* to one of its ports */
    void (*ipa)(void *context, uint32_t value, uint32_t changed);   /* the modem's SMP2P entry "ipa" (item 435) */
} AmethystModemClient;                     /* any callback may be null */

/* The client's first port, or -19 off, -28 no slot. The structure is copied. */
int amethyst_modem_register(const AmethystModemClient *client, void *context);
/* 0 not up (yet), 1 the router is up and the EFS service runs, -1 failed or stopped: it does not come back in this boot. */
int amethyst_modem_state(void);
/* One data packet from one of the client's ports. 0 queued (copied), -1 refused, -19 no link, -12 no memory or queue full. */
int amethyst_modem_send(uint32_t from, uint32_t node, uint32_t port, const void *body, uint32_t length);
/* Announces a QMI service (version | instance << 8) on one of the client's ports. */
int amethyst_modem_publish(uint32_t service, uint32_t instance, uint32_t port);
int amethyst_modem_close_port(uint32_t port);

/* Reads a range of image/ipa_fws.* in the phone's firmware partition (the only names allowed). 0, -1 refused or not there, -19 no link. */
int amethyst_modem_firmware(const char *name, uint64_t offset, void *to, uint32_t length);

/* IPA: our SMP2P entry "ipa" (item 428). Sets the bits of mask to value and rings the modem. All bits stay 0 until this is called. */
int amethyst_modem_ipa_bits(uint32_t mask, uint32_t value);
/* SMEM item 497 (0xb000 bytes), made before the modem starts and zeroed then. 0 and the address (mapped uncached), or -19. */
int amethyst_modem_ipa_memory(volatile uint8_t **va, uint64_t *pa, uint32_t *bytes);
/* 1: the IPA driver may set its hardware up now (SMEM, rails voted, the modem not started); poll or see amethyst_modem_hold. */
int amethyst_modem_ipa_window(void);
/* Keeps the modem from being started until released (on = 0) or 10 s have passed. For an IPA set-up that has to come first. */
void amethyst_modem_hold(int on);
#ifdef __cplusplus
}
#endif
#endif
