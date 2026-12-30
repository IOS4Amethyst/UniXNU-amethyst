/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* What the IPA driver offers to the telephony bridge ("cell"). From the modem driver it needs only modem/AmethystModem.h and ModemShared.h.
 *
 * Off unless /chosen amethyst-ipa (u32) = N asks for steps 1..N, and nothing at all happens before amethyst_modem_state() is 1.
 * Step 1 reads and logs only. It has no storage access; firmware comes from the phone's own partition.
 *
 * Packets are bare IPv4/IPv6, at most 1500 bytes; mux 1..4 is the data session the bridge bound with WDS "bind mux data port" on
 * endpoint type 4 (embedded), interface 1. */
#ifndef AMETHYST_IPA_H
#define AMETHYST_IPA_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
enum {
    AipaLook = 1,     /* reads only: SMMU state, SMEM item 497, IP0 in the command database */
    AipaClock = 2,    /* votes IP0, reads the IPA and GSI identity registers; N = 2 drops the vote again */
    AipaFirmware = 3, /* GSI firmware through PAS 15, unless GSI already runs */
    AipaSmmu = 4,     /* context bank for stream 0x4a0 */
    AipaRingsUp = 5,  /* four event rings and channels allocated */
    AipaCommand = 6,  /* resources, timers, command channel started, one no-op */
    AipaTables = 7,   /* modem SRAM cleared, empty tables */
    AipaQmi = 8,      /* INIT_DRIVER, INIT_COMPLETE, the modem's filter rules installed and acknowledged */
    AipaWan = 9,      /* data channels running */
};
/* Runs on the IPA thread with its lock held: copy the packet and return. */
typedef void (*AmethystIpaReceive)(void *context, uint32_t mux, const uint8_t *ip, uint32_t bytes, uint32_t family);
void amethyst_ipa_receiver(AmethystIpaReceive receive, void *context);
/* 1 data can flow, 0 not yet, -1 failed or the modem stopped (no second start in this boot), -19 off. */
int amethyst_ipa_state(void);
/* 0 queued (copied); -16 all eight slots in use, -22 not an IP packet or a bad mux, -19 not running. May sleep on a lock. */
int amethyst_ipa_send(uint32_t mux, const uint8_t *ip, uint32_t bytes);
/* Started once, after amethyst_modem_start (AmethystTouchSnapshot.cpp). */
void amethyst_ipa_start(void);
#ifdef __cplusplus
}
#endif
#endif
