/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The linear vibration motor driver of the Redmi Note 14 Pro+ (amethyst) on QUPv3 SE7, reset on gpio125, interrupt on gpio124. Xiaomi fits
 * one of three parts (the stock dtbo's amethyst-haptics.dtsi lists both nodes; whichever driver probes keeps the part):
 *   Awinic AW8697  at 0x5A: register 0x00 reads 0x97          (kernel drivers/input/misc/aw86927_haptic/aw8697.c)
 *   Awinic AW86927 at 0x5A: registers 0x57,0x58 read 0x92,0x70  (aw86927.c; aw_haptic.c awinic_read_chipid tells the two apart)
 *   SI SIH6887     at 0x6B: register 0x00 reads 0x87          (drivers/input/misc/si_haptic/sih688x.c)
 * All three take the same waveform library, aw8697_haptic.bin ([checksum hi, lo][RAM base hi, lo][RAM image from the base]), and number
 * their effects the same way: vib_effect_id_boundary is 10 for every node, so the long vibration the stock drivers loop for a timed or
 * constant effect is wave 11 (effect_id_boundary + 1; aw8697_haptic_play_effect_seq, aw86927_haptic_play_effect_seq, haptic.c's
 * RAM_LOOP path).
 *
 * iOS drives the actuator with a 7-bit envelope (NativeIOA2Audio's Actuator endpoint, one amplitude per bucket). This file plays it the
 * way the stock drivers play a timed vibration: the long wave in RAM loop mode, boost bypassed, its gain following the envelope, stopped
 * when the envelope reaches zero. On the AW86927 (the part amethyst has) it also does what aw86927_haptic_init and set_gain do around
 * that: the full register setup, the f0 measurement and trim, the battery-voltage gain compensation, and stock effect 0 (the click, wave 1
 * at the boosted voltage) for a sharp start. Not done: RTP streaming and the other short effects; the AW8697 and SIH6887 keep their efuse
 * trim. Pure code: the caller owns the bus, so the host test drives it with a register model. */
#ifndef AMETHYST_HAPTICS_H
#define AMETHYST_HAPTICS_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define HAP_ADDRESS_AW 0x5au
#define HAP_ADDRESS_SIH 0x6bu
#define HAP_LOOP_WAVE 11u          /* vib_effect_id_boundary 10, plus one */
#define HAP_CLICK_WAVE 1u           /* stock effect 0 (FF click), plus one */
#define HAP_GAIN_FULL 0x80u        /* DATDBG, PLAYCFG2 and PWM_PRE_GAIN all take 0..0x80, 0x80 being full scale */
#define HAP_RAM_MAX 6144u          /* SIH_RAMDATA_BUFFER_SIZE; the Awinic parts hold at least as much */
#define HAP_VERIFY_BYTES 64u       /* how much of the upload is read back */

enum {HAP_NONE = 0, HAP_AW8697 = 1, HAP_AW86927 = 2, HAP_SIH688X = 3};
enum {HAP_OK = 0, HAP_ERR_BUS = 1, HAP_ERR_ABSENT = 2, HAP_ERR_RAM = 3, HAP_ERR_VERIFY = 4, HAP_ERR_STANDBY = 5};

typedef struct {
    /* 0 on success. */
    int (*read8)(void *ctx, uint8_t address, uint8_t reg, uint8_t *value);
    /* bytes[0] is the register, then 1..7 data bytes; 0 on success. RAMDATA takes consecutive bytes as consecutive RAM addresses. */
    int (*write)(void *ctx, uint8_t address, const uint8_t *bytes, uint32_t length);
    void (*sleep_ms)(void *ctx, uint32_t ms);
    void *ctx;
} HapBus;

typedef struct {
    uint8_t family, address, gain, playing;
    uint16_t id, base;           /* chip id as read; RAM base address from the library */
    uint32_t ram_bytes;          /* bytes uploaded */
    int error;                   /* HAP_ERR_* of the last failure */
    uint32_t standby_timeouts;
    /* AW86927 measurements (hap_calibrate); 0 until read. */
    uint16_t vbat_mv;            /* battery at the part, within the stock 3500..4500 mV limits */
    uint16_t f0, cont_f0;        /* the motor's resonance from its back-EMF after the drive, and while driven, in 0.1 Hz (stock 1700) */
    uint32_t coil_mohm;          /* the motor coil's resistance */
    uint8_t trim;                /* the LRA trim written */
} Hap;

typedef struct {uint8_t glb, sysst, sysst2, sysint;} HapState;

/* Finds the part (the caller has pulsed its reset line) and soft-resets it. 0, or -1 with h->error. */
int hap_identify(const HapBus *bus, Hap *h);
/* The DT's settings for the part found: PWM rate and boost for AW8697, boost voltage and PWM for AW86927, drive boost for SIH6887. */
int hap_init(const HapBus *bus, Hap *h);
/* 0 when the library is long enough, its checksum holds and its image fits HAP_RAM_MAX. */
int hap_ram_valid(const uint8_t *data, size_t size);
/* Uploads the library into the part's RAM and reads the first HAP_VERIFY_BYTES back. */
int hap_load_ram(const HapBus *bus, Hap *h, const uint8_t *data, size_t size);
/* The envelope's 7-bit amplitude as a gain (0 stays 0; 127 is full scale). */
uint8_t hap_gain(uint8_t amplitude);
/* Starts the long wave looping at gain (from standby). */
int hap_play(const HapBus *bus, Hap *h, uint8_t gain);
/* Changes the gain of the running loop. */
int hap_set_gain(const HapBus *bus, Hap *h, uint8_t gain);
/* AW86927: reads battery voltage and coil resistance, drives the motor for a few cycles to measure its resonance, and trims the wave clock to
 * it as the stock driver does when that is within 7 % of 170 Hz. Other parts: nothing. 0, or -1 with h->error. */
int hap_calibrate(const HapBus *bus, Hap *h);
/* AW86927: reads the battery voltage the gain compensation uses (stops playback). Other parts: nothing. */
int hap_read_vbat(const HapBus *bus, Hap *h);
/* AW86927: plays stock effect 0 once at the boosted voltage; it stops by itself after 18 ms. -1 on the other parts. */
int hap_click(const HapBus *bus, Hap *h, uint8_t gain);
/* AW86927: global state (7 RAM playing, 0 standby), status, status 2 and the latched interrupts, which reading clears. */
int hap_state(const HapBus *bus, Hap *h, HapState *state);
/* Stops the loop and waits for standby (the part brakes on its own). */
int hap_stop(const HapBus *bus, Hap *h);

#ifdef __cplusplus
}
#endif
#endif
