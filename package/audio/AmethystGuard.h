/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* What stands between iOS's samples and the FS1945 speaker amplifiers while the vendor's DSP speaker protection is not running. Everything
 * here can only make the output quieter or switch it off; nothing raises a level. Pure code (host test: tests/guard_host.c).
 *
 * 1  Fault guard, always on with FS19xx parts: the status register (0x00) is read while playing and its fault bits (fs1958.c:10-19) lead to
 *    a cut or to a pause with the amplifiers off. The parts protect themselves in hardware; this keeps the music from driving them
 *    straight back into the same fault. In every log so far both parts read 0x0042 (PLL and clock present, no fault) while playing.
 * 2  Limiter, off by default (amethyst-audio bit 16): a first-order high-pass against cone excursion and a slow limit on the average
 *    power against voice coil heating. Its three constants are GUESSES, not vendor data: the vendor's are in the DSP calibration. */
#ifndef AMETHYST_GUARD_H
#define AMETHYST_GUARD_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

/* FS19XX status bits (fs1958.c FS19XX_BOVDS.. : register 0x00, bit in the second digit). */
#define GUARD_FS_BOV  (1u << 0)
#define GUARD_FS_PLL  (1u << 1)     /* normal state, not a fault */
#define GUARD_FS_OTP  (1u << 2)     /* over temperature */
#define GUARD_FS_OV   (1u << 3)
#define GUARD_FS_UV   (1u << 4)
#define GUARD_FS_OC   (1u << 5)     /* over current */
#define GUARD_FS_CLK  (1u << 6)     /* normal state, not a fault */
#define GUARD_FS_OTW  (1u << 8)     /* temperature warning */
#define GUARD_FS_BOP  (1u << 9)     /* battery protection */
#define GUARD_FS_BOL  (1u << 10)
#define GUARD_FS_HARD (GUARD_FS_OTP | GUARD_FS_OV | GUARD_FS_OC)
#define GUARD_FS_SOFT (GUARD_FS_BOV | GUARD_FS_UV | GUARD_FS_OTW | GUARD_FS_BOP | GUARD_FS_BOL)

#define GUARD_AMPS 2u
#define GUARD_CUT_STEP 6u           /* dB per soft fault */
#define GUARD_CUT_MAX 24u
#define GUARD_HOLD_MS 10000u        /* without a fault for this long: 1 dB of the cut comes back per second */
#define GUARD_OFF_MS 10000u         /* amplifiers off after a hard fault */
#define GUARD_TRIPS 3u              /* hard faults before the amplifiers stay off until the next boot */

typedef struct {
    uint32_t cut;                   /* dB taken off on top of the fixed attenuation */
    uint32_t trips, soft;           /* hard and soft faults acted on */
    uint32_t seen;                  /* every fault bit seen since boot, amplifier 1's in the upper half */
    uint8_t hard_run[GUARD_AMPS];   /* consecutive reads with a hard fault */
    uint8_t soft_run[GUARD_AMPS];
    uint8_t unread[GUARD_AMPS];     /* consecutive reads that failed */
    uint8_t off;                    /* the amplifiers must be off */
    uint64_t off_until, last_fault, last_step;
} Guard;

enum {GuardKeep = 0, GuardPowerOff = 1};

/* One status read of amplifier amp at now (ms). A fault counts at the second read in a row, so one odd read does nothing; a failed read
 * must not be passed in. GuardPowerOff: switch the amplifiers off now (and keep them off while guard_blocked). */
int guard_status(Guard *g, unsigned amp, uint16_t status, uint64_t now);
/* A status read of amplifier amp that got no answer. At the second in a row the part cannot be watched: the output comes down one step, once
 * until it answers again, and if its last answer was a hard fault it is switched off as if the fault had been read twice. */
int guard_unread(Guard *g, unsigned amp, uint64_t now);
/* Lets a cut come back slowly. Call often. */
void guard_tick(Guard *g, uint64_t now);
/* The amplifiers may not be powered at this time. */
int guard_blocked(Guard *g, uint64_t now);
/* q15 reduced by cut dB; never more than q15. */
uint32_t guard_gain(uint32_t q15, uint32_t cut);

typedef struct {
    int32_t x1[2], y1[2];           /* high-pass state */
    uint32_t mean[2];               /* running mean square per channel, full scale 2^30 */
    uint32_t gain;                  /* Q15, 0 means not started (32768) */
    uint32_t low;                   /* the lowest gain since boot, Q15 */
} Limiter;
#define LIMIT_HPF_Q15 32339         /* GUESS: 100 Hz at 48 kHz, 1 - 2 pi 100 / 48000 */
#define LIMIT_MEAN (1u << 25)       /* GUESS: mean square of -15 dB full scale, after volume and attenuation */
#define LIMIT_SHIFT 7u              /* GUESS: 2^7 periods of 10 ms, 1.3 s */

/* One 10 ms period of 48 kHz stereo in place, after volume and attenuation. No output sample exceeds the largest input sample of the period. */
void limiter_run(Limiter *l, int16_t *stereo, uint32_t frames);

#ifdef __cplusplus
}
#endif
#endif
