/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* One short mobile data session on the first SIM slot, as a test of the whole path: activate the card if the modem left it waiting, open the
 * IPA's data port, connect, send a few DNS questions and pings, count the answers, disconnect. A plain state machine without kernel calls
 * (AmethystData.cpp drives it, tests/data_host.c tests it).
 *
 * cell_data_allowed() is the complete list of messages. None of them writes to the card, to a stored profile, to a preference or to NV.
 * Never logged and never put in the results: the application id, the addresses, any identity. Formats: libqmi data/qmi-service-*.json and
 * UniXNU/QcomSdx70Baseband (BSD-2-Clause-Patent). */
#ifndef AMETHYST_CELL_DATA_H
#define AMETHYST_CELL_DATA_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

enum {DataUim, DataNas, DataDpm, DataWda, DataWds, DataServices};   /* also the local port: base + this */
enum {DsOnline, DsCard, DsActivate, DsServing, DsPort, DsFormat, DsMux, DsBind, DsFamily, DsStart, DsSettings, DsTraffic, DsStop, DsDone};
enum {DataFailPin = -2, DataFailLink = -3, DataFailSilent = -4, DataFailRefused = -5, DataFailNetwork = -6, DataFailCard = -7, DataFailDropped = -8,
      DataFailSettings = -9};
enum {DataRoaming = 10, DataRoamingUnknown = 11};   /* in registered: a network, but not (surely) the home one: no connection */
#define DATA_MUX 1u
#define DATA_PINGS 8u             /* DNS questions, and as many pings; under 2 KB in all */
#define DATA_PACKET 128u
#define DATA_CARD_MS 30000u
#define DATA_NETWORK_MS 120000u

struct cell_data_test {
    int32_t state;                /* 0 waiting for the modem, 1 working, 2 finished, or a DataFail code (step says where) */
    uint32_t step;
    int32_t error, call_end, verbose_type, verbose_reason;   /* the last QMI error and why a call was refused */
    uint32_t link, waiting, sent_at, due, step_at, tries, transaction, apn, activated;
    struct {uint32_t up, node, port;} server[DataServices];
    int32_t app, pin, registered;
    uint8_t aid_length, aid[32];
    uint32_t handle, mtu;
    uint8_t address[4], dns[4], dns2[4];   /* network order; dns2 may be 0 */
    uint32_t hold, release, prepared;      /* stay connected without test packets until release; the data port is set up */
    uint32_t questions, pings, answers, echoes, foreign, rtt_ms, packet_at[2];
};
struct cell_data_out {
    uint32_t slot, node, port, length;   /* a message from local port base + slot */
    uint32_t packet;                     /* or an IP packet of this many bytes, for the IPA */
    uint8_t body[DATA_PACKET];
};

int cell_data_allowed(uint32_t service, const uint8_t *body, uint32_t length);
void cell_data_init(struct cell_data_test *t);
void cell_data_link(struct cell_data_test *t, int up);
/* After init: a session for AmethystCellNet.cpp instead of the test. It is up while cell_data_open() is 1; setting t->release ends it. */
void cell_data_hold(struct cell_data_test *t);
int cell_data_open(const struct cell_data_test *t);
int cell_data_again(struct cell_data_test *t, uint32_t now);   /* a finished or failed session starts over: 1 done, 0 not possible now */
void cell_data_service(struct cell_data_test *t, uint32_t service, uint32_t node, uint32_t port, int up);
/* online: the radio is on; path: the IPA's data channels run. 1: send out, then report the result with cell_data_sent. */
int cell_data_next(struct cell_data_test *t, uint32_t now, int online, int path, struct cell_data_out *out);
void cell_data_sent(struct cell_data_test *t, uint32_t now, int result);
void cell_data_message(struct cell_data_test *t, uint32_t now, uint32_t slot, uint32_t node, uint32_t from, const uint8_t *body, uint32_t length);
void cell_data_packet(struct cell_data_test *t, uint32_t now, uint32_t mux, const uint8_t *ip, uint32_t bytes);
#ifdef __cplusplus
}
#endif
#endif
