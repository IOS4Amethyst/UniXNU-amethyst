/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Read-only questions to the modem over QMI: operating mode, SIM present, registration, signal. A plain state machine without kernel calls
 * (AmethystCell.cpp drives it, tests/cell_host.c tests it).
 *
 * It can send exactly four messages, each a bare 7-byte header without any field: there is nothing in them that could set anything.
 * cell_request_allowed() is that list; everything else is refused, whatever its name. Message numbers and answer layouts: libqmi
 * data/qmi-service-{dms,uim,nas}.json (facts only). Not yet compared with this modem's answers.
 *
 * Identities are never read: no message here asks for IMEI, IMSI, ICCID or a number, the AID in the card status is stepped over, and
 * operator and cell fields are left alone. The results are small numbers only. */
#ifndef AMETHYST_CELL_QUERY_H
#define AMETHYST_CELL_QUERY_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

enum { CellDms, CellUim, CellNas, CellServices };              /* also the local port: base + this */
enum { CellMode, CellCard, CellServing, CellSignal, CellSteps }; /* one round, in this order */
#define CELL_HEADER 7u
#define CELL_ROUNDS 10u          /* then it stops for this boot */
#define CELL_ROUND_MS 30000u
#define CELL_ANSWER_MS 5000u
#define CELL_LATE_LIMIT 3u       /* unanswered in a row: stop */
#define CELL_SETTLE_LIMIT 15u    /* the modem starts in mode 5 (seen on the phone, 2026-12-30): ask again this often ... */
#define CELL_SETTLE_MS 2000u     /* ... and this far apart before giving up */

/* state: 0 waiting for the modem, 1 asking, 2 finished; -2 the radio is not off, -3 the link went away, -4 no answers */
struct cell_query {
    int32_t state, error;                                      /* error: the last QMI error, or -60 for a late answer */
    uint32_t online;                                           /* 1: the radio may be on (its switch is set); 0: then stop asking */
    uint32_t link, step, waiting, due, since, late, transaction;
    uint32_t settling;                                         /* answers in a row with a mode that is neither off nor online */
    uint32_t rounds, sent, answered, timeouts, bad;
    struct { uint32_t up, node, port; } server[CellServices];
    int32_t mode;                                              /* -1 unknown, 1 low power (libqmi QmiDmsOperatingMode) */
    int32_t cards;                                             /* -1 unknown, else the number of slots */
    struct { uint8_t state, app, pin; } card[2];               /* card 0 absent, 1 present, 2 error; app 7 ready; pin 1 needed, 3 off */
    int32_t registered, radio;                                 /* -1 unknown; 0 no, 1 home, 2 searching, 3 denied; 8 LTE, 12 NR */
    int32_t lte_rsrp, nr_rsrp;                                 /* dBm, 0 unknown */
};
struct cell_out { uint32_t slot, node, port; uint8_t body[CELL_HEADER]; };

int cell_request_allowed(uint32_t service, const uint8_t *body, uint32_t length);
void cell_init(struct cell_query *q);
void cell_link(struct cell_query *q, int up);
void cell_service(struct cell_query *q, uint32_t service, uint32_t node, uint32_t port, int up);
/* 1: send out from local port base + slot, then report the result with cell_sent. Milliseconds may wrap. */
int cell_next(struct cell_query *q, uint32_t now, struct cell_out *out);
void cell_sent(struct cell_query *q, uint32_t now, int result);
void cell_data(struct cell_query *q, uint32_t now, uint32_t slot, uint32_t node, uint32_t from, const uint8_t *body, uint32_t length);
#ifdef __cplusplus
}
#endif
#endif
