/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* See AmethystHaptics.h. Register names and sequences follow the stock drivers in BluedMC-Amethyst/android_kernel_xiaomi_sm7635
 * drivers/input/misc (aw86927_haptic/aw8697.[ch], aw86927_haptic/aw86927.[ch], aw86927_haptic/aw_haptic.c, si_haptic/sih688x*.[ch]);
 * the values come from the stock dtbo's amethyst-haptics.dtsi. */
#include "AmethystHaptics.h"

/* AW8697 */
#define A7_ID 0x00u
#define A7_SYSINT 0x02u
#define A7_SYSCTRL 0x04u       /* RAMINIT 5, PLAY_MODE 3:2 (RAM 0), BST_MODE 1 (boost 1, bypass 0), WORK_MODE 0 (standby 1) */
#define A7_GO 0x05u
#define A7_WAVSEQ1 0x07u
#define A7_WAVLOOP1 0x0fu      /* sequence 1's loop count in 7:4, 15 forever */
#define A7_BASE_ADDRH 0x21u    /* then BASE_ADDRL, FIFO_AEH, FIFO_AEL, FIFO_AFH, FIFO_AFL */
#define A7_PWMDBG 0x2eu        /* PWM rate 6:5, 24 kHz = 2 */
#define A7_BSTDBG1 0x31u
#define A7_ANADBG 0x35u        /* IOC 3:2, 4.65 A = 3 */
#define A7_DATDBG 0x39u        /* gain */
#define A7_BSTDBG4 0x3au       /* boost voltage 5:1 */
#define A7_RAMADDRH 0x40u
#define A7_RAMDATA 0x42u
#define A7_GLB_STATE 0x46u     /* 3:0 zero in standby */
#define A7_TSET 0x4du
#define A7_R_SPARE 0x5du
#define A7_CHIP_ID 0x97u
/* amethyst-haptics.dtsi aw8697_vib_*: bstdbg <48 235 212>, tset 26, r_spare 104, bst_vol 14. */
static const uint8_t kA7Bstdbg[3] = {48, 235, 212};
#define A7_TSET_DT 26u
#define A7_R_SPARE_DT 104u
#define A7_BST_VOL_DT 14u

/* AW86927 */
#define A9_RSTCFG 0x00u
#define A9_SYSST 0x01u         /* BST_SCP 7, BST_OVP 6, UVL 5, OCD 2, OT 1, DONE 0; SYSINT 0x02 latches the same */
#define A9_SYSINT 0x02u
#define A9_SYSST2 0x04u        /* BST_OK 4, VBG_OK 3, LDO_OK 2 */
#define A9_PLAYCFG1 0x06u      /* BST_MODE 7 (boost 1, bypass 0), boost voltage 6:0 */
#define A9_PLAYCFG2 0x07u      /* gain */
#define A9_PLAYCFG3 0x08u      /* AUTO_BST 4, BRK 2, PLAY_MODE 1:0 (RAM 0) */
#define A9_PLAYCFG4 0x09u      /* STOP 1, GO 0 */
#define A9_WAVCFG1 0x0au
#define A9_WAVCFG9 0x12u       /* sequence 1's loop count in 7:4 */
#define A9_CONTCFG1 0x18u      /* BRK_BST_MD 6, EN_F0_DET 5 */
#define A9_CONTCFG5 0x1cu      /* BST_BRK_GAIN 7:4, BRK_GAIN 3:0 */
#define A9_CONTCFG6 0x1du      /* TRACK_EN 7, DRV1_LVL 6:0 */
#define A9_CONTCFG7 0x1eu      /* DRV2_LVL */
#define A9_CONTCFG8 0x1fu      /* DRV1_TIME, then CONTCFG9 DRV2_TIME */
#define A9_CONTCFG10 0x21u     /* BRK_TIME */
#define A9_CONTCFG11 0x22u     /* TRACK_MARGIN */
#define A9_CONTCFG13 0x24u     /* TSET 7:4, BEMF_SET 3:0 */
#define A9_CONTCFG14 0x25u     /* F_LRA_F0 high, low: 384 kHz / value */
#define A9_CONTCFG16 0x27u     /* CONT_F0 high, low */
#define A9_RTPCFG1 0x2du       /* base address high in 4:0, then RTPCFG2 low */
#define A9_RTPCFG3 0x2fu       /* FIFO_AEH 7:4, FIFO_AFH 3:0; RTPCFG4 AEL; RTPCFG5 AFL */
#define A9_GLBRD5 0x3fu        /* 3:0 zero in standby */
#define A9_RAMADDRH 0x40u
#define A9_RAMDATA 0x42u
#define A9_SYSCTRL3 0x45u      /* STANDBY 5, EN_RAMINIT 2 */
#define A9_SYSCTRL4 0x46u      /* WAVDAT rate 6:5, 24 kHz = 0 */
#define A9_SYSCTRL5 0x47u
#define A9_PWMCFG1 0x48u       /* PRC_EN 7, PRCTIME 6:0 */
#define A9_PWMCFG2 0x49u       /* PRCT_MODE 6 (valid 0) */
#define A9_PWMCFG3 0x4au       /* PR_EN 7 */
#define A9_VBATCTRL 0x4cu      /* VBAT_MODE 6 (hardware 1) */
#define A9_DETCFG1 0x4du       /* ADC_FS 3:2 (96 kHz 1), DET_GO 1:0 */
#define A9_DETCFG2 0x4eu       /* DET_SEQ0 6:3 (VBAT 0, RL 3), D2S_GAIN 2:0 */
#define A9_DETRD1 0x4fu        /* result 9:8, then DETRD2 7:0 */
#define A9_IDH 0x57u
#define A9_TMCFG 0x5bu
#define A9_ANACFG13 0x72u      /* boost peak current 7:4, 3.75 A = 8 */
#define A9_ANACFG12 0x71u      /* BST_SKIP 7 (off 1) */
#define A9_ANACFG15 0x74u      /* BST_PEAK_MODE 7 */
#define A9_ANACFG16 0x75u      /* BST_SRC 4 */
#define A9_ANACFG20 0x79u      /* TRIM_LRA 5:0 */
#define A9_CHIP_ID 0x9270u
#define A9_BST_VOL_DT 95u      /* aw86927_vib_bst_vol_ram; the driver keeps it within 0x28..0x70 */

/* aw86927_vib_* in amethyst-haptics.dtsi */
#define A9_F0_PRE 1700u        /* 0.1 Hz */
#define A9_F0_PERCENT 7u
#define A9_DRV1_LVL 127u
#define A9_DRV2_LVL 54u
#define A9_DRV1_TIME 4u
#define A9_DRV2_TIME 6u
#define A9_BRK_TIME 8u
#define A9_TRACK_MARGIN 12u
#define A9_TSET_BEMF (6u << 4 | 2u)
#define A9_BRK_GAINS (5u << 4 | 8u)
#define A9_D2S_GAIN 4u         /* the code for x10 */
#define A9_D2S_TIMES 10u
#define A9_VBAT_REFER 4150u
#define A9_VBAT_MIN 3500u
#define A9_VBAT_MAX 4500u

/* SIH688x */
#define S_ID 0x00u             /* writing 0xaa resets the part */
#define S_SYSINT 0x02u
#define S_SYSCTRL1 0x04u       /* RAMINIT 7, LOWPOWER 6, STOP_MODE 1 (right now 1) */
#define S_SYSCTRL2 0x06u       /* BOOST_BYPASS 0 */
#define S_PWM_PRE_GAIN 0x07u
#define S_IDLE_DEL_CNT 0x0bu
#define S_SYSSST 0x0eu         /* STANDBY 0 */
#define S_GO 0x0fu             /* STOP_TRIG_EN 3, F0_SEQ_GO 2, RTP_GO 1, RAM_GO 0 */
#define S_WAVESEQ1 0x10u
#define S_WAVELOOP1 0x18u      /* sequence 1's loop count in 7:4 */
#define S_BASE_ADDRH 0x20u
#define S_RTPCFG1 0x22u        /* AF low, then AE low */
#define S_RTPCFG3 0x24u        /* AF high 7:4, AE high 3:0 */
#define S_RAMADDRH 0x28u
#define S_RAMDATA 0x2au
#define S_ANA_CTRL3 0x43u      /* drive boost: (volts x10 - 35) x 1000 / 625 */
#define S_ANA_CTRL5 0x45u
#define S_ANA_CTRL6 0x46u
#define S_CHIP_ID 0x87u
#define S_DRV_BST_DT 95u       /* vib_bst_vol_default: 9.5 V */

static int rd(const HapBus *b, Hap *h, uint8_t reg, uint8_t *v) {
    if (b->read8(b->ctx, h->address, reg, v)) {h->error = HAP_ERR_BUS; return -1;}
    return 0;
}
static int wr(const HapBus *b, Hap *h, uint8_t reg, uint8_t v) {
    const uint8_t bytes[2] = {reg, v};
    if (b->write(b->ctx, h->address, bytes, 2)) {h->error = HAP_ERR_BUS; return -1;}
    return 0;
}
static int bits(const HapBus *b, Hap *h, uint8_t reg, uint8_t mask, uint8_t v) {
    uint8_t old;
    if (rd(b, h, reg, &old)) return -1;
    return wr(b, h, reg, (uint8_t)((old & ~mask) | (v & mask)));
}
/* Consecutive bytes into one data port, seven to a transfer. */
static int stream(const HapBus *b, Hap *h, uint8_t reg, const uint8_t *data, uint32_t length) {
    uint8_t bytes[8];
    bytes[0] = reg;
    for (uint32_t i = 0; i < length; ) {
        const uint32_t n = length - i < 7 ? length - i : 7;
        for (uint32_t k = 0; k < n; ++k) bytes[1 + k] = data[i + k];
        if (b->write(b->ctx, h->address, bytes, n + 1)) {h->error = HAP_ERR_BUS; return -1;}
        i += n;
    }
    return 0;
}
static void nap(const HapBus *b, uint32_t ms) {if (b->sleep_ms) b->sleep_ms(b->ctx, ms);}

int hap_identify(const HapBus *bus, Hap *h) {
    *h = (Hap){0};
    uint8_t v = 0, lo = 0;
    h->address = HAP_ADDRESS_AW;
    if (!bus->read8(bus->ctx, HAP_ADDRESS_AW, A7_ID, &v)) {
        if (v == A7_CHIP_ID) {
            h->family = HAP_AW8697;
            h->id = v;
        } else if (!bus->read8(bus->ctx, HAP_ADDRESS_AW, A9_IDH, &v) && !bus->read8(bus->ctx, HAP_ADDRESS_AW, A9_IDH + 1, &lo)) {
            h->id = (uint16_t)(v << 8 | lo);
            if (h->id == A9_CHIP_ID) h->family = HAP_AW86927;
        }
        if (h->family) {
            if (wr(bus, h, A7_ID, 0xaa)) return -1;   /* awinic_sw_reset, the same for both parts */
            nap(bus, 3);
            return 0;
        }
    }
    h->address = HAP_ADDRESS_SIH;
    if (!bus->read8(bus->ctx, HAP_ADDRESS_SIH, S_ID, &v) && v == S_CHIP_ID) {
        h->family = HAP_SIH688X;
        h->id = v;
        if (wr(bus, h, S_ID, 0xaa)) return -1;
        nap(bus, 4);
        return 0;
    }
    h->address = 0;
    h->error = HAP_ERR_ABSENT;
    return -1;
}

int hap_init(const HapBus *bus, Hap *h) {
    switch (h->family) {
    case HAP_AW8697:
        /* aw8697_haptic_init: standby, 24 kHz PWM, the DT's boost settings, TSET, R_SPARE, 4.65 A over-current; RAM playback's boost
         * voltage. The LRA trim stays on its efuse source: nothing here calibrates f0. */
        if (bits(bus, h, A7_SYSCTRL, 1u << 0, 1u << 0) || bits(bus, h, A7_PWMDBG, 3u << 5, 2u << 5)) return -1;
        for (unsigned i = 0; i < 3; ++i) if (wr(bus, h, (uint8_t)(A7_BSTDBG1 + i), kA7Bstdbg[i])) return -1;
        if (wr(bus, h, A7_TSET, A7_TSET_DT) || wr(bus, h, A7_R_SPARE, A7_R_SPARE_DT) || bits(bus, h, A7_ANADBG, 3u << 2, 3u << 2) ||
            bits(bus, h, A7_BSTDBG4, 31u << 1, A7_BST_VOL_DT << 1)) return -1;
        return 0;
    case HAP_AW86927:
        /* aw86927_haptic_init: 24 kHz; misc_para_init (behind the test-mode key: boost skip off, peak limiting, slew, PWM protection, brake
         * and detection settings of the DT); the gain register in use (GAIN_BYPASS off); boost voltage; 3.75 A peak current; motor
         * protection on; automatic boost and brake off; the battery compensation in software. */
        if (bits(bus, h, A9_SYSCTRL4, 3u << 5, 0) || wr(bus, h, A9_TMCFG, 0x7d) || wr(bus, h, A9_SYSCTRL5, 0x5a) ||
            bits(bus, h, A9_ANACFG12, 1u << 7, 1u << 7) || bits(bus, h, A9_ANACFG15, 1u << 7, 1u << 7) ||
            bits(bus, h, A9_ANACFG16, 1u << 4, 0) || wr(bus, h, A9_PWMCFG1, 0xa0) || bits(bus, h, A9_CONTCFG1, 1u << 6, 0) ||
            wr(bus, h, A9_CONTCFG10, A9_BRK_TIME) || wr(bus, h, A9_CONTCFG13, A9_TSET_BEMF) || wr(bus, h, A9_CONTCFG5, A9_BRK_GAINS) ||
            bits(bus, h, A9_DETCFG2, 7u, A9_D2S_GAIN) || bits(bus, h, A9_ANACFG13, 15u << 4, 8u << 4) || wr(bus, h, A9_TMCFG, 0x00) ||
            bits(bus, h, A9_SYSCTRL4, 1u, 1u) || bits(bus, h, A9_PLAYCFG1, 0x7fu, A9_BST_VOL_DT) || bits(bus, h, A9_PWMCFG2, 1u << 6, 0) ||
            bits(bus, h, A9_PWMCFG1, 1u << 7, 1u << 7) || bits(bus, h, A9_PWMCFG3, 1u << 7, 1u << 7) ||
            bits(bus, h, A9_PLAYCFG3, 1u << 4 | 1u << 2, 0) || bits(bus, h, A9_VBATCTRL, 1u << 6, 0)) return -1;
        return 0;
    case HAP_SIH688X: {
        /* sih688x_init: idle delay 0, wait-detect FIFO off is the reset state, drive boost for 9.5 V with its 8-10 V current and
         * over-current selections, low power mode. */
        const uint8_t boost = (uint8_t)((S_DRV_BST_DT - 35u) * 1000u / 625u);
        if (wr(bus, h, S_IDLE_DEL_CNT, 0) || wr(bus, h, S_ANA_CTRL3, boost) || bits(bus, h, S_ANA_CTRL5, 7u << 5, 2u << 5) ||
            bits(bus, h, S_ANA_CTRL5, 7u << 1, 3u << 1) || bits(bus, h, S_ANA_CTRL6, 3u << 5, 2u << 5) ||
            bits(bus, h, S_SYSCTRL1, 1u << 6, 1u << 6)) return -1;
        return 0;
    }
    default:
        h->error = HAP_ERR_ABSENT;
        return -1;
    }
}

int hap_ram_valid(const uint8_t *data, size_t size) {
    if (!data || size < 5 || size - 4 > HAP_RAM_MAX) return -1;
    uint16_t sum = 0;
    for (size_t i = 2; i < size; ++i) sum = (uint16_t)(sum + data[i]);
    return sum == (uint16_t)(data[0] << 8 | data[1]) ? 0 : -1;
}

/* RAM address registers (high, low) for the part; the Awinic parts keep 5 bits of the high byte. */
static int ram_address(const HapBus *bus, Hap *h, uint16_t address) {
    switch (h->family) {
    case HAP_AW8697: return wr(bus, h, A7_RAMADDRH, (uint8_t)(address >> 8)) || wr(bus, h, A7_RAMADDRH + 1, (uint8_t)address) ? -1 : 0;
    case HAP_AW86927: return bits(bus, h, A9_RAMADDRH, 0x1f, (uint8_t)(address >> 8)) || wr(bus, h, A9_RAMADDRH + 1, (uint8_t)address) ? -1 : 0;
    default: return wr(bus, h, S_RAMADDRH, (uint8_t)(address >> 8)) || wr(bus, h, S_RAMADDRH + 1, (uint8_t)address) ? -1 : 0;
    }
}
static int ram_init(const HapBus *bus, Hap *h, int on) {
    switch (h->family) {
    case HAP_AW8697: return bits(bus, h, A7_SYSCTRL, 1u << 5, on ? 1u << 5 : 0);
    case HAP_AW86927: return bits(bus, h, A9_SYSCTRL3, 1u << 2, on ? 1u << 2 : 0);
    default: return bits(bus, h, S_SYSCTRL1, 1u << 7, on ? 1u << 7 : 0);
    }
}

int hap_load_ram(const HapBus *bus, Hap *h, const uint8_t *data, size_t size) {
    if (!h->family) {h->error = HAP_ERR_ABSENT; return -1;}
    if (hap_ram_valid(data, size)) {h->error = HAP_ERR_RAM; return -1;}
    const uint16_t base = (uint16_t)(data[2] << 8 | data[3]);
    const uint16_t ae = h->family == HAP_AW8697 ? (uint16_t)(base >> 2) : (uint16_t)(base >> 1);   /* aw86927 and sih: half */
    const uint16_t af = (uint16_t)(base - (base >> 2));
    const uint32_t length = (uint32_t)(size - 4);
    h->base = base;
    if (ram_init(bus, h, 1)) return -1;
    switch (h->family) {
    case HAP_AW8697: {
        /* aw8697_container_update */
        const uint8_t regs[6] = {(uint8_t)(base >> 8), (uint8_t)base, (uint8_t)(ae >> 8), (uint8_t)ae, (uint8_t)(af >> 8), (uint8_t)af};
        for (unsigned i = 0; i < 6; ++i) if (wr(bus, h, (uint8_t)(A7_BASE_ADDRH + i), regs[i])) return -1;
        break;
    }
    case HAP_AW86927:
        /* aw86927_container_update: stop, base (RTP and RAM), FIFO thresholds */
        if (wr(bus, h, A9_PLAYCFG4, 1u << 1) || bits(bus, h, A9_RTPCFG1, 0x1f, (uint8_t)(base >> 8)) ||
            wr(bus, h, A9_RTPCFG1 + 1, (uint8_t)base) || bits(bus, h, A9_RTPCFG3, 0xf0, (uint8_t)((ae >> 4) & 0xf0)) ||
            wr(bus, h, A9_RTPCFG3 + 1, (uint8_t)ae) || bits(bus, h, A9_RTPCFG3, 0x0f, (uint8_t)((af >> 8) & 0x0f)) ||
            wr(bus, h, A9_RTPCFG3 + 2, (uint8_t)af)) return -1;
        break;
    default:
        /* sih688x_update_ram_config */
        if (wr(bus, h, S_BASE_ADDRH, (uint8_t)(base >> 8)) || wr(bus, h, S_BASE_ADDRH + 1, (uint8_t)base) ||
            wr(bus, h, S_RTPCFG1, (uint8_t)af) || wr(bus, h, S_RTPCFG1 + 1, (uint8_t)ae) ||
            bits(bus, h, S_RTPCFG3, 0xf0, (uint8_t)((af >> 8) << 4)) || bits(bus, h, S_RTPCFG3, 0x0f, (uint8_t)(ae >> 8))) return -1;
        break;
    }
    const uint8_t port = h->family == HAP_SIH688X ? S_RAMDATA : A7_RAMDATA;
    if (ram_address(bus, h, base) || stream(bus, h, port, data + 4, length)) return -1;
    /* Read the start back (the drivers' AW_CHECK_RAM_DATA and sih688x_check_ram_data do the same with the address set again). */
    if (ram_address(bus, h, base)) return -1;
    const uint32_t check = length < HAP_VERIFY_BYTES ? length : HAP_VERIFY_BYTES;
    for (uint32_t i = 0; i < check; ++i) {
        uint8_t v;
        if (rd(bus, h, port, &v)) return -1;
        if (v != data[4 + i]) {ram_init(bus, h, 0); h->error = HAP_ERR_VERIFY; return -1;}
    }
    if (ram_init(bus, h, 0)) return -1;
    h->ram_bytes = length;
    return 0;
}

uint8_t hap_gain(uint8_t amplitude) {
    if (amplitude > 127) amplitude = 127;
    return (uint8_t)((amplitude * HAP_GAIN_FULL + 126u) / 127u);
}

static int gain_reg(const HapBus *bus, Hap *h, uint8_t gain) {
    if (gain > HAP_GAIN_FULL) gain = HAP_GAIN_FULL;
    const uint8_t reg = h->family == HAP_AW8697 ? A7_DATDBG : h->family == HAP_AW86927 ? A9_PLAYCFG2 : S_PWM_PRE_GAIN;
    uint32_t level = gain;
    /* aw86927_haptic_set_gain with ram_vbat_comp: the level for 4150 mV, scaled to the battery and capped at the stock limit. */
    if (h->family == HAP_AW86927 && h->vbat_mv) {
        level = level * A9_VBAT_REFER / h->vbat_mv;
        if (level > 128u * A9_VBAT_REFER / A9_VBAT_MIN) level = 128u * A9_VBAT_REFER / A9_VBAT_MIN;
    }
    if (wr(bus, h, reg, (uint8_t)level)) return -1;
    h->gain = gain;
    return 0;
}

int hap_play(const HapBus *bus, Hap *h, uint8_t gain) {
    if (!h->family || !h->ram_bytes) {h->error = h->family ? HAP_ERR_RAM : HAP_ERR_ABSENT; return -1;}
    switch (h->family) {
    case HAP_AW8697:
        /* RAM loop (aw8697_haptic_play_mode RAM_LOOP, set_repeat_wav_seq): wave 11 forever, RAM mode, active, boost bypassed. */
        if (wr(bus, h, A7_WAVSEQ1, HAP_LOOP_WAVE) || wr(bus, h, A7_WAVSEQ1 + 1, 0) || bits(bus, h, A7_WAVLOOP1, 0xf0, 0xf0) ||
            bits(bus, h, A7_SYSCTRL, 3u << 2, 0) || bits(bus, h, A7_SYSCTRL, 1u << 0, 0)) return -1;
        {uint8_t clear; if (rd(bus, h, A7_SYSINT, &clear)) return -1;}
        if (bits(bus, h, A7_SYSCTRL, 1u << 1, 0) || gain_reg(bus, h, gain) || bits(bus, h, A7_GO, 1u, 1u)) return -1;
        break;
    case HAP_AW86927:
        if (wr(bus, h, A9_WAVCFG1, HAP_LOOP_WAVE) || wr(bus, h, A9_WAVCFG1 + 1, 0) || bits(bus, h, A9_WAVCFG9, 0xf0, 0xf0) ||
            bits(bus, h, A9_PLAYCFG3, 3u, 0) || bits(bus, h, A9_PLAYCFG1, 1u << 7, 0) || gain_reg(bus, h, gain) ||
            wr(bus, h, A9_PLAYCFG4, 1u)) return -1;
        break;
    default:
        /* sih_ram_play(RAM_LOOP): wave 11, sequence 1 forever, boost bypassed, then RAM_GO. */
        if (wr(bus, h, S_WAVESEQ1, HAP_LOOP_WAVE) || wr(bus, h, S_WAVESEQ1 + 1, 0) || bits(bus, h, S_SYSCTRL2, 1u, 1u) ||
            bits(bus, h, S_WAVELOOP1, 0xf0, 0xf0)) return -1;
        {uint8_t clear; if (rd(bus, h, S_SYSINT, &clear)) return -1;}
        if (gain_reg(bus, h, gain) || bits(bus, h, S_GO, 1u, 1u)) return -1;
        break;
    }
    h->playing = 1;
    return 0;
}

int hap_set_gain(const HapBus *bus, Hap *h, uint8_t gain) {
    if (!h->family) {h->error = HAP_ERR_ABSENT; return -1;}
    return gain_reg(bus, h, gain);
}

/* Polls the part's state register every 2 ms, up to tries, until standby. */
static int wait_standby(const HapBus *bus, Hap *h, uint8_t reg, uint8_t mask, uint8_t want, unsigned tries) {
    for (unsigned i = 0; i < tries; ++i) {
        uint8_t v;
        if (rd(bus, h, reg, &v)) return -1;
        if ((v & mask) == want) return 0;
        nap(bus, 2);
    }
    h->standby_timeouts++;
    return 1;
}

int hap_stop(const HapBus *bus, Hap *h) {
    if (!h->family) {h->error = HAP_ERR_ABSENT; return -1;}
    int r;
    switch (h->family) {
    case HAP_AW8697:
        /* aw8697_haptic_stop: GO off, wait for standby, standby. */
        if (bits(bus, h, A7_GO, 1u, 0)) return -1;
        r = wait_standby(bus, h, A7_GLB_STATE, 0x0f, 0, 40);
        if (r < 0 || bits(bus, h, A7_SYSCTRL, 1u << 0, 1u << 0)) return -1;
        break;
    case HAP_AW86927:
        /* aw86927_haptic_stop: STOP, wait for standby, else force it. */
        if (wr(bus, h, A9_PLAYCFG4, 1u << 1)) return -1;
        r = wait_standby(bus, h, A9_GLBRD5, 0xff, 0, 40);
        if (r < 0) return -1;
        if (r > 0 && (bits(bus, h, A9_SYSCTRL3, 1u << 5, 1u << 5) || bits(bus, h, A9_SYSCTRL3, 1u << 5, 0))) return -1;
        break;
    default:
        /* sih688x_stop: GO off, wait for the brake, then idle (stop right now, all GO off with stop-trigger, back to stop-at-end). */
        if (wr(bus, h, S_GO, 0x10)) return -1;
        r = wait_standby(bus, h, S_SYSSST, 1u, 1u, 200);
        if (r < 0 || bits(bus, h, S_SYSCTRL1, 1u << 1, 1u << 1) || wr(bus, h, S_GO, 1u << 3)) return -1;
        nap(bus, 2);
        if (bits(bus, h, S_SYSCTRL1, 1u << 1, 0)) return -1;
        {uint8_t clear; if (rd(bus, h, S_SYSINT, &clear)) return -1;}
        break;
    }
    h->playing = 0;
    return r > 0 ? 1 : 0;
}

static int rd16(const HapBus *bus, Hap *h, uint8_t reg, uint16_t *v) {
    uint8_t hi, lo;
    if (rd(bus, h, reg, &hi) || rd(bus, h, (uint8_t)(reg + 1), &lo)) return -1;
    *v = (uint16_t)(hi << 8 | lo);
    return 0;
}
/* One conversion of the detection ADC (aw86927_haptic_get_vbat, get_lra_resistance): DET_SEQ0 picks the input. */
static int detect(const HapBus *bus, Hap *h, uint8_t input, uint16_t *code) {
    if (hap_stop(bus, h) < 0 || ram_init(bus, h, 1)) return -1;
    int e = bits(bus, h, A9_DETCFG2, 15u << 3, (uint8_t)(input << 3)) || bits(bus, h, A9_DETCFG1, 3u, 1u);
    if (!e) {
        nap(bus, 3);
        e = bits(bus, h, A9_DETCFG1, 3u, 0) || rd16(bus, h, A9_DETRD1, code);
    }
    if (ram_init(bus, h, 0) || e) return -1;
    *code &= 0x3ff;
    return 0;
}

int hap_read_vbat(const HapBus *bus, Hap *h) {
    uint16_t code;
    if (h->family != HAP_AW86927) return 0;
    if (detect(bus, h, 0, &code)) return -1;
    const uint32_t mv = 5u * 1215u * code / 1024u;
    h->vbat_mv = (uint16_t)(mv < A9_VBAT_MIN ? A9_VBAT_MIN : mv > A9_VBAT_MAX ? A9_VBAT_MAX : mv);
    return 0;
}

static int lra_trim(const HapBus *bus, Hap *h, uint8_t trim) {
    h->trim = trim;
    return wr(bus, h, A9_TMCFG, 0x7d) || wr(bus, h, A9_ANACFG20, trim) || wr(bus, h, A9_TMCFG, 0x00) ? -1 : 0;
}
/* aw86927_calculate_cali_step: steps of 0.24 %, rounded, as a 6-bit two's complement number. */
static uint8_t trim_for(uint32_t f0) {
    int step = 100000 * ((int)f0 - (int)A9_F0_PRE) / ((int)f0 * 24);
    step = step >= 0 ? (step + 5) / 10 : (step - 5) / 10;
    return (uint8_t)(step & 0x3f);
}

int hap_calibrate(const HapBus *bus, Hap *h) {
    uint16_t code, period;
    uint8_t rate;
    if (h->family != HAP_AW86927) return 0;
    if (hap_read_vbat(bus, h)) return -1;
    if (rd(bus, h, A9_DETCFG1, &rate) || bits(bus, h, A9_DETCFG1, 3u << 2, 1u << 2) || detect(bus, h, 3, &code) ||
        bits(bus, h, A9_DETCFG1, 3u << 2, rate)) return -1;
    h->coil_mohm = 607500u * code / (1024u * A9_D2S_TIMES);
    /* aw86927_haptic_cont_get_f0: untrimmed, a tracked continuous drive with the brake on, which ends by itself. */
    if (lra_trim(bus, h, 0) || bits(bus, h, A9_PLAYCFG3, 3u, 2u) || bits(bus, h, A9_PLAYCFG1, 1u << 7, 0) ||
        bits(bus, h, A9_CONTCFG1, 1u << 5, 1u << 5) || bits(bus, h, A9_PLAYCFG3, 1u << 2, 1u << 2) ||
        bits(bus, h, A9_VBATCTRL, 1u << 6, 1u << 6) || wr(bus, h, A9_CONTCFG6, 1u << 7 | A9_DRV1_LVL) ||
        wr(bus, h, A9_CONTCFG7, A9_DRV2_LVL) || wr(bus, h, A9_CONTCFG8, A9_DRV1_TIME) || wr(bus, h, A9_CONTCFG8 + 1, A9_DRV2_TIME) ||
        wr(bus, h, A9_CONTCFG11, A9_TRACK_MARGIN) || wr(bus, h, A9_PLAYCFG4, 1u)) return -1;
    nap(bus, 5);
    const int r = wait_standby(bus, h, A9_GLBRD5, 0xff, 0, 300);
    if (r < 0) return -1;
    if (!r) {
        if (rd16(bus, h, A9_CONTCFG14, &period)) return -1;
        h->f0 = (uint16_t)(period > 58 ? 3840000u / period : 0);
        if (rd16(bus, h, A9_CONTCFG16, &period)) return -1;
        h->cont_f0 = (uint16_t)(period > 58 ? 3840000u / period : 0);
    }
    if (bits(bus, h, A9_VBATCTRL, 1u << 6, 0) || bits(bus, h, A9_CONTCFG1, 1u << 5, 0) || bits(bus, h, A9_PLAYCFG3, 1u << 2, 0)) return -1;
    if (h->f0 >= A9_F0_PRE * (100u - A9_F0_PERCENT) / 100u && h->f0 <= A9_F0_PRE * (100u + A9_F0_PERCENT) / 100u &&
        lra_trim(bus, h, trim_for(h->f0))) return -1;
    return hap_stop(bus, h) < 0 ? -1 : 0;
}

int hap_click(const HapBus *bus, Hap *h, uint8_t gain) {
    if (h->family != HAP_AW86927 || !h->ram_bytes) {h->error = h->family ? HAP_ERR_RAM : HAP_ERR_ABSENT; return -1;}
    /* aw86927_haptic_play_effect_seq, RAM mode: the wave once, boosted to the DT's voltage. */
    if (wr(bus, h, A9_WAVCFG1, HAP_CLICK_WAVE) || wr(bus, h, A9_WAVCFG1 + 1, 0) || bits(bus, h, A9_WAVCFG9, 0xf0, 0) ||
        bits(bus, h, A9_PLAYCFG3, 3u, 0) || wr(bus, h, A9_PLAYCFG1, 1u << 7 | A9_BST_VOL_DT) || gain_reg(bus, h, gain) ||
        wr(bus, h, A9_PLAYCFG4, 1u)) return -1;
    return 0;
}

int hap_state(const HapBus *bus, Hap *h, HapState *s) {
    *s = (HapState){0};
    if (h->family != HAP_AW86927) return 0;
    return rd(bus, h, A9_GLBRD5, &s->glb) || rd(bus, h, A9_SYSST, &s->sysst) || rd(bus, h, A9_SYSST2, &s->sysst2) ||
           rd(bus, h, A9_SYSINT, &s->sysint) ? -1 : 0;
}
