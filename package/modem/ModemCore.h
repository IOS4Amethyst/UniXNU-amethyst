/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The decisions of the modem bring-up, without hardware: the order of the steps and the stage limit, what must hold before the modem may
 * start, how its SMP2P bits move the state, the image checks, and the votes several clients share on one rail. */
#ifndef AMETHYST_MODEM_CORE_H
#define AMETHYST_MODEM_CORE_H
#include <stdint.h>
#include "QcomMdt.h"
#ifdef __cplusplus
extern "C" {
#endif

/* /chosen amethyst-modem = N runs steps 1..N and stops. Up to ModemLoaded nothing of the modem has run and everything is undone at the stop.
 * ModemStarted always waits for ready; at limits ModemStarted..ModemHello the modem is stopped again after a short look, because without
 * RMTFS its watchdog bites. From ModemServed on it stays up. */
enum ModemStage {
    ModemOff = 0,
    ModemPreflight = 1,  /* shared owner up, no memory conflict, SMEM partition, low memory passes a pattern test */
    ModemFirmware = 2,   /* modem.mdt parsed and checked */
    ModemEfsCopied = 3,  /* modemst1, modemst2, fsg, fsc copied to RAM and compared with a second read */
    ModemSmem = 4,       /* items 497 and 428, entries master-kernel and ipa */
    ModemRmtfsMemory = 5,/* RMTFS buffer assigned to HLOS and MSS_MSA */
    ModemRails = 6,      /* cx.lvl and mss.lvl */
    ModemMetadata = 7,   /* PAS init image and memory setup */
    ModemLoaded = 8,     /* segments in the carveout */
    ModemStarted = 9,    /* authenticate and reset */
    ModemReady = 10,     /* ready bit within 5 s, no fatal bit */
    ModemGlink = 11,     /* GLINK version agreed */
    ModemHello = 12,     /* the modem's hello */
    ModemServed = 13,    /* first RMTFS request answered */
    ModemStable = 14,    /* 40 s after ready without a fatal bit */
};
#define MODEM_READY_MS 5000u      /* qcom_q6v5_pas.c:811 */
#define MODEM_STABLE_MS 40000u
#define MODEM_LOOK_MS 10000u      /* how long a limited run is watched before it is stopped */

typedef struct {
    uint32_t limit;
    int32_t stage;       /* the last step done; negative: the step that failed */
    int32_t error;
    uint8_t image_ok, efs_ok, smem_ok, memory_ok, rmtfs_ok, rails_ok, loaded_ok;  /* what modem_may_start asks */
    uint8_t running, ready, handed_over, fatal, stopping;
    uint32_t slave;
} ModemCore;

void modem_core_init(ModemCore *c, uint32_t limit);
/* Step done: sets its fact and returns 1 when the next step may run, 0 to stop here (the limit, an earlier failure or a skipped step). */
int modem_core_done(ModemCore *c, int stage);
void modem_core_fail(ModemCore *c, int stage, int error);
/* Every condition for authenticate-and-reset, whatever the caller did: above all a complete, verified EFS copy. */
int modem_may_start(const ModemCore *c);
/* 1 when a run that reached ready is to be stopped again (see the enum). */
int modem_core_brief(const ModemCore *c);

enum {ModemEventNone = 0, ModemEventReady = 1, ModemEventHandover = 2, ModemEventFatal = 4, ModemEventStopped = 8};
/* The slave-kernel value; returns the new events, each reported once per run. Bits are ignored unless the modem was started. */
uint32_t modem_core_slave(ModemCore *c, uint32_t value);

/* The image: everything the loader will rely on, on top of qcom_mdt_parse. */
enum {ModemImageOk = 0, ModemImageMetadata = -20, ModemImageSpan = -21, ModemImagePlace = -22, ModemImageOverlap = -23, ModemImageEntry = -24};
int modem_image_check(const QcomMdtImage *image, uint64_t base, uint64_t size, uint64_t metadata_capacity);

/* One rail, several clients of the same RSC driver: the resource takes one value per driver, so the highest wish is sent. */
#define RAIL_NAMES 6u
#define RAIL_CLIENTS 8u
typedef struct {struct {char name[8]; uint32_t level[RAIL_CLIENTS];} rail[RAIL_NAMES]; uint32_t count;} RailVotes;
/* Notes client's wish and returns the level to send, or -1 (bad client or name, table full). */
int64_t rail_votes_set(RailVotes *v, const char *name, uint32_t client, uint32_t level);

/* The mode to ask the modem for now (1 low power, 0 online), or -1 for nothing. Online only with the switch (/chosen amethyst-modem-radio = 1)
 * and once the modem is stable (ModemStable); before that, and always without the switch, anything but low power goes back to low power. */
int modem_radio_want(const ModemCore *c, int allowed, int mode);
/* QMI DMS (service 2) Set Operating Mode (0x2e): 1 when a client's message asks for anything but low power. Only the driver itself, through
 * modem_radio_want, ever turns the radio on. */
int modem_radio_blocked(uint32_t service, const uint8_t *message, uint32_t length);

#ifdef __cplusplus
}
#endif
#endif
