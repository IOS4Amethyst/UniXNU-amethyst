/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The two speaker amplifiers of the Redmi Note 14 Pro+ (amethyst), top at 0x34 (left, also the earpiece through the spksw switch on
 * gpio35) and bottom at 0x35 (right), on QUPv3 SE12. Xiaomi fits either Awinic AW882xx parts or FourSemi FS1945 parts: the stock
 * aw882xx_dlkm reads the AW product id at register 0x00 and, when it is not one of its six, hands the part to the FourSemi driver if
 * register 0x03 reads 0x2900 (BluedMC-Amethyst/android_kernel_xiaomi_sm7635-modules xiaomi/aw882xx/aw882xx.c). This file does the same
 * and holds the register sequences for both families; the caller owns the bus. Every register is 8-bit with a 16-bit big-endian value.
 *
 * AW882xx: soft reset, channel select, then the stock start order (aw882xx_device.c aw882xx_device_start, pll-check-disable as the
 * amethyst DT has it): power on, amplifier on, I2S feedback on, unmute. The vendor's per-profile register container (aw882xx_acf.bin)
 * is not applied: the parts run from their reset values (48 kHz, 64 fs, 32-bit I2S), which this board's I2S port matches.
 *
 * FS1945 (FS19xx): the vendor preset fs19xx.fsm holds per-amplifier register tables (fsm_core.c fsm_parse_preset, fsm_write_reg_tbl);
 * the common table and the music scene's are written after the chip's I2C reset, as fs19xx_reg_init does, then fs19xx_start_up's
 * sequence (I2S rate, PLL for the bit clock, all blocks on, power up, volume, DAC on, temperature sensing). Without a preset the part is
 * only identified. Pure code: no I/O of its own, so the host test drives it with a register model. */
#ifndef AMETHYST_AMPS_H
#define AMETHYST_AMPS_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define AMP_COUNT 2u
#define AMP_ADDRESS_TOP 0x34u
#define AMP_ADDRESS_BOTTOM 0x35u

typedef struct {
    /* 0 on success. */
    int (*read16)(void *ctx, uint8_t address, uint8_t reg, uint16_t *value);
    int (*write16)(void *ctx, uint8_t address, uint8_t reg, uint16_t value);
    void (*sleep_ms)(void *ctx, uint32_t ms);
    void *ctx;
} AmpBus;

enum {AmpNone = 0, AmpAw882xx = 1, AmpFs19xx = 2};

/* One AW882xx variant: where its mute and I2S (feedback) enable live. Power-down (bit 0) and amplifier power-down (bit 1) are in
 * SYSCTRL (0x04) and the channel select in I2SCTRL (0x06) bits 11:10 on all six. */
typedef struct {
    uint16_t id;
    uint8_t hmute_reg, hmute_bit;
    uint8_t i2sen_reg, i2sen_bit;
} AwVariant;
extern const AwVariant amp_aw_variants[6];

typedef struct {
    uint8_t address;
    uint8_t right;              /* 0 top (left channel), 1 bottom (right channel) */
    uint8_t family;             /* AmpNone, AmpAw882xx, AmpFs19xx */
    uint8_t powered;
    uint16_t id;                /* AW product id, or the FS chip id (register 0x03) */
    uint16_t status;            /* the last status read: AW SYSST (0x01), FS STATUS (0x00) */
    const AwVariant *aw;
    const uint8_t *fs_list;     /* this amplifier's device list in the FS preset (null without one) */
    uint32_t fs_regs;           /* FS preset register writes done */
    int32_t error;              /* the last failure (AmpErr...) */
} Amp;

enum {
    AmpOk = 0, AmpErrBus = -1, AmpErrUnknown = -2, AmpErrNoPreset = -3, AmpErrPreset = -4, AmpErrReset = -5, AmpErrPll = -6,
    AmpErrArgs = -7,
};

/* Reads the ids and fills family, id and aw. AmpErrUnknown when neither family answers with a known id. */
int amp_identify(const AmpBus *bus, Amp *amp);

/* AW882xx: soft reset and channel select (the amplifier stays powered down). */
int amp_aw_init(const AmpBus *bus, Amp *amp);
/* FS19xx: the chip's I2C reset and the preset's common and music tables. preset/size: the whole fs19xx.fsm. */
int amp_fs_init(const AmpBus *bus, Amp *amp, const uint8_t *preset, size_t size);

/* Power up once the SoC sends the bit clock (bclk Hz: the FS PLL needs it; rate Hz), or power down. volume: FS 0..255 (255 = 0 dB),
 * ignored by AW. */
int amp_power(const AmpBus *bus, Amp *amp, int on, uint32_t bclk, uint32_t rate, uint8_t volume);
/* Reads the status register into amp->status. */
int amp_read_status(const AmpBus *bus, Amp *amp);

/* The preset checks fsm_parse_preset makes (size field, CRC-16 over the device lists); 0 when valid. */
int amp_fs_preset_valid(const uint8_t *preset, size_t size);
/* The device list for the amplifier at address, or null. */
const uint8_t *amp_fs_preset_list(const uint8_t *preset, size_t size, uint8_t address);
/* The FS PLL words (registers 0xA1..0xA3) for a bit clock, from fs1958.c's table (the amethyst stock 12.288 MHz values); 0 when the
 * clock is not in the table. */
int amp_fs_pll(uint32_t bclk, uint16_t out[3]);

#ifdef __cplusplus
}
#endif
#endif
