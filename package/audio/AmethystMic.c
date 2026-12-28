/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* From rootstockos/UniXNU-asteroids a3683b0 package/AsteroidsAudioProbe.cpp (micPins .. micPath); see AmethystMic.h. */
#include "AmethystMic.h"

/* WCD9378 registers (the 32-bit paged SDCA space, wcd9378-registers.h). */
#define W_ANA_BIAS 0x40180001u
#define W_ANA_TX_CH1 0x4018000eu
#define W_ANA_TX_CH2 0x4018000fu
#define W_BIAS_VBG_FINE 0x40180029u
#define W_MBHC_SPARE_1 0x40180058u
#define W_MICB1_TEST2 0x4018006cu
#define W_MICB2_TEST2 0x4018006fu
#define W_MICB3_TEST2 0x40180072u
#define W_TXFE_DIV 0x4018007bu
#define W_SLEEP_CTL 0x40180103u
#define W_TX_CH12_MUX 0x4018012eu
#define W_TX_CLK_CTL 0x40180417u
#define W_PDM_WD0 0x40180465u
#define W_PDM_WD1 0x40180466u
#define W_EFUSE16 0x401804c0u
#define W_SYS_USAGE 0x40180501u
#define W_SM0_MB_SEL 0x401805b0u
#define W_PART_ID0 0x40100068u
#define W_PART_ID1 0x40100069u
#define W_AMP_STAT 0x40880000u
#define W_AMP_ACT 0x40880008u
#define W_JACK_STAT 0x40c80000u
#define W_JACK_ACT 0x40c80008u
#define W_JACK_GRP 0x40c00008u
#define W_SM_ACT(n) (0x41080008u + 0x400000u * (n))
#define W_SM_STAT(n) (0x41080000u + 0x400000u * (n))
#define W_SM0_MICB 0x41000098u
#define W_SM0_USAGE 0x410000a0u
#define W_SM0_REQ_PS 0x41000108u
#define W_SM0_ACT_PS 0x41080100u

#define MICB_2V75 0x05u         /* micbias usage code for 2.75 V, the stock level (qcom,cdc-micbias1-mv 2750) */
#define PS_ON 0x00u
#define PS_OFF 0x03u            /* SDCA power state 3 */

#define TX_MUX (0x100u + 8u * m->dec)        /* LPASS_CDC_TX_INP_MUX_ADC_MUXn_CFG0 */
#define TX_PATH (0x400u + 0x80u * m->dec)    /* LPASS_CDC_TXn_TX_PATH_CTL; +4 CFG0, +0xc VOL_CTL (lpass-cdc-registers.h:61-64) */
#define PATH_RATE 0x0fu
#define PATH_MUTE 0x10u
#define PATH_CLOCK 0x20u
/* TX_DEC3 volume 102 of a control that starts at -84 (SOC_SINGLE_S8_TLV -84..40): +18 dB */
#define TX_VOLUME 18u

static uint32_t get(Mic *m, unsigned w, uint32_t o) {return m->io.rd(m->io.ctx, w, o);}
static void put(Mic *m, unsigned w, uint32_t o, uint32_t v) {m->io.wr(m->io.ctx, w, o, v);}
static void set(Mic *m, unsigned w, uint32_t o, uint32_t mask, uint32_t v) {put(m, w, o, (get(m, w, o) & ~mask) | v);}
static void us(Mic *m, uint32_t n) {m->io.delay_us(m->io.ctx, n);}
static void ms(Mic *m, uint32_t n) {m->io.sleep_ms(m->io.ctx, n);}

/* ---- SoundWire commands ---- */
static uint8_t next_id(Mic *m) {m->id = m->id < 14 ? (uint8_t)(m->id + 1) : 0; return m->id;}
static int swr_write(Mic *m, uint8_t dev, uint16_t reg, uint8_t value)
{
    unsigned i;
    for (i = 0; i < 100 && ((get(m, MicSwr, m->status) >> 8) & 0x1f) >= 8; ++i) us(m, 50);
    if (i == 100) return 0;
    /* a broadcast (device 15) carries command id 0xf (T90: with an ordinary id it never landed) */
    const uint8_t id = dev == 15 ? 0xf : next_id(m);
    put(m, MicSwr, m->wr, reg | (uint32_t)id << 16 | (uint32_t)dev << 20 | (uint32_t)value << 24);
    us(m, 50);
    return 1;
}
static int swr_read(Mic *m, uint8_t dev, uint16_t reg, uint8_t *value)
{
    const uint8_t id = next_id(m);
    put(m, MicSwr, m->rd, reg | (uint32_t)id << 16 | (uint32_t)dev << 20 | 1u << 24);
    for (unsigned i = 0; i < 200; ++i) {
        if ((get(m, MicSwr, m->status) >> 16) & 0x1f) {
            const uint32_t v = get(m, MicSwr, m->fifo);
            if (((v >> 8) & 0xf) == id) {*value = (uint8_t)v; return 1;}
            put(m, MicSwr, 0x308, 1);           /* flush: a stale answer */
            break;
        }
        us(m, 50);
    }
    m->timeouts++;
    return 0;
}
/* T94-T96: both page registers before every access, SCP 0x48 = bits 30:23, 0x49 = bits 22:15 (regmap-swr.c's order). */
static int wcd_page(Mic *m, uint32_t reg)
{
    return swr_write(m, m->dev, 0x48, (uint8_t)(reg >> 23)) && swr_write(m, m->dev, 0x49, (uint8_t)(reg >> 15));
}
static int wcd_write(Mic *m, uint32_t reg, uint8_t value)
{
    return wcd_page(m, reg) && swr_write(m, m->dev, (uint16_t)((reg & 0x7fff) | 0x8000), value);
}
static int wcd_read(Mic *m, uint32_t reg, uint8_t *value)
{
    return wcd_page(m, reg) && swr_read(m, m->dev, (uint16_t)((reg & 0x7fff) | 0x8000), value);
}
static int wcd_update(Mic *m, uint32_t reg, uint8_t mask, uint8_t value)
{
    uint8_t v = 0;
    return wcd_read(m, reg, &v) && wcd_write(m, reg, (uint8_t)((v & ~mask) | (value & mask)));
}

void mic_reset(Mic *m)
{
    put(m, MicReset, 4, 0);
    /* GPIO, output, 16 mA (volcano-pinctrl.dtsi wcd_reset_active); bit 12: the TLMM owns this eGPIO (T42: without it the pad stays low) */
    put(m, MicReset, 0, 1u << 12 | 1u << 9 | 7u << 6);
    ms(m, 1);
    put(m, MicReset, 4, 1u << 1);
    ms(m, 5);
}

static void pins_and_macros(Mic *m)
{
    /* amethyst-audio-lpi-pinctrl.dtsi:1945-2042 tx_swr_*_active: function 1, 4 mA (bits 8:6 = 1), slew 1; the clock without pull, the data lines
     * bus hold. Slew offsets: qcom,lpi-slew-offset-tbl, volcano-audio.dtsi:84 (0, 2, 4, and 6 for gpio14). */
    static const struct {uint8_t pin, slew, pull;} pins[] = {{0, 0, 0}, {1, 2, 2}, {2, 4, 2}, {14, 6, 2}};
    for (unsigned i = 0; i < sizeof pins / sizeof *pins; ++i) {
        put(m, MicLpi, pins[i].pin * 0x1000u, 1u << 6 | 1u << 2 | pins[i].pull);
        set(m, MicSlew, 0, 3u << pins[i].slew, 1u << pins[i].slew);
    }
    /* VA macro: frame sync generator (qcom,fs-gen-sequence), microphone clock dividers, SoundWire clock with a reset pulse */
    set(m, MicVa, 0x0, 0, 1);
    set(m, MicVa, 0x4, 0, 3);
    set(m, MicVa, 0x4, 2, 1);
    set(m, MicVa, 0x80, 0, 2);
    for (uint32_t r = 0xd0; r <= 0xd8; r += 4) set(m, MicVa, r, 0xee, 0xcc);
    set(m, MicVa, 0x8, 0, 2);
    set(m, MicVa, 0x8, 0, 1);
    set(m, MicVa, 0x8, 2, 0);
    /* TX macro clock */
    set(m, MicTx, 0x0, 0, 1);
    set(m, MicTx, 0x4, 0, 1);
}

/* mainline's qcom_swrm_init for a v1.7 master. */
static int master(Mic *m)
{
    m->version = get(m, MicSwr, 0x0);
    if ((m->version >> 24) != 1) return MicErrVersion;
    const int cpu1 = m->version >= 0x01060000;
    m->wr = cpu1 ? 0x31c : 0x300; m->rd = cpu1 ? 0x320 : 0x304; m->status = cpu1 ? 0x328 : 0x30c; m->fifo = cpu1 ? 0x334 : 0x318;
    put(m, MicSwr, 0x008, 1);
    put(m, MicSwr, 0x008, 1);
    ms(m, 1);
    put(m, MicSwr, 0x101c, 1u << 3 | 7u);                       /* bank 0: 50 rows, 16 columns */
    put(m, MicSwr, 0x500, 1);                                   /* auto enumeration */
    put(m, MicSwr, 0x204, 0x1ffff);
    set(m, MicSwr, 0x1048, 0x3e0000, 0x1fu << 17);
    put(m, MicSwr, 0x018, 1);                                   /* the link manager is the CPU's (EE 1), and its own bus clock start */
    put(m, MicSwr, 0x1044, 4);
    put(m, MicSwr, 0x314, 0x80000007u);
    put(m, MicSwr, 0x004, 1);
    put(m, MicSwr, 0x004, 2);
    put(m, MicSwr, 0x208, 0xffffffffu);
    put(m, MicSwr, 0x210, 0x1ffff);                             /* as mainline; its line stays disabled in the GIC, this code polls */
    put(m, MicSwr, 0x004, 3);
    us(m, 1000);
    for (unsigned i = 0; i < 200 && !(get(m, MicSwr, 0x14) & 1); ++i) us(m, 500);
    m->link = get(m, MicSwr, 0x14);
    for (unsigned i = 0; i < 200 && !((m->slaves = get(m, MicSwr, 0x1090)) & 0x3fffcu); ++i) ms(m, 5);
    m->dev = 0;
    for (unsigned d = 1; d < 9; ++d) {
        if (!((m->slaves >> (2 * d)) & 3)) continue;
        const uint32_t lo = get(m, MicSwr, 0x530 + 8 * d), hi = get(m, MicSwr, 0x534 + 8 * d);
        /* the device with Qualcomm's manufacturer id, else the first */
        if ((lo >> 24 | (hi & 0xff) << 8) != 0x0217 && m->dev) continue;
        m->dev = (uint8_t)d;
        m->id_low = lo;
        m->id_high = hi;
    }
    return m->dev ? MicOk : MicErrNoCodec;
}

static int codec(Mic *m)
{
    const uint8_t d = m->dev;
    uint8_t v = 0, id0 = 0, id1 = 0;
    if (!(swr_write(m, d, 0x4d, 0x01) && swr_write(m, d, 0x62, 0x02) && swr_write(m, d, 0x72, 0x02) &&     /* 19.2 MHz base, scale / 2 */
          swr_read(m, d, 0x41, &v) && swr_write(m, d, 0x41, v | 3) &&
          swr_write(m, d, 0xf4, 0xff) && swr_write(m, d, 0xf8, 0x0b) && swr_write(m, d, 0xfc, 0xff))) return MicErrCodec;
    if (wcd_read(m, W_PART_ID0, &id0) && wcd_read(m, W_PART_ID1, &id1)) m->part = id0 | (uint32_t)id1 << 8;
    v = 0;
    if (!(wcd_read(m, W_EFUSE16, &v) && wcd_update(m, W_MBHC_SPARE_1, 0x03, v ? 0x01 : 0x03) &&
          wcd_update(m, W_SLEEP_CTL, 0x0e, 0x0e) && wcd_update(m, W_SLEEP_CTL, 0x80, 0x80))) return MicErrCodec;
    ms(m, 1);
    if (!wcd_update(m, W_SLEEP_CTL, 0x40, 0x40)) return MicErrCodec;
    ms(m, 1);
    if (!(wcd_update(m, W_BIAS_VBG_FINE, 0xf0, 0xb0) && wcd_update(m, W_ANA_BIAS, 0x80, 0x80) && wcd_update(m, W_ANA_BIAS, 0x40, 0x40))) return MicErrCodec;
    ms(m, 10);
    if (!(wcd_update(m, W_ANA_BIAS, 0x40, 0) && wcd_update(m, W_TX_CLK_CTL, 0x01, 0x01) && wcd_update(m, W_TXFE_DIV, 0x80, 0x80) &&
          wcd_update(m, W_PDM_WD0, 0x18, 0x10) && wcd_update(m, W_PDM_WD1, 0x18, 0x10) && wcd_update(m, W_MICB1_TEST2, 0x07, 0x01) &&
          wcd_update(m, W_MICB2_TEST2, 0x07, 0x01) && wcd_update(m, W_MICB3_TEST2, 0x07, 0x01) && wcd_update(m, W_SM0_MB_SEL, 0x03, 0x01) &&
          wcd_update(m, W_SM0_MB_SEL + 1, 0x03, 0x02) && wcd_update(m, W_SM0_MB_SEL + 2, 0x03, 0x03) && wcd_update(m, W_SYS_USAGE, 0x0f, 0)))
        return MicErrCodec;
    /* class load: each function off, on, settled, its sticky status cleared */
    if (!(wcd_write(m, W_AMP_ACT, 0) && wcd_write(m, W_AMP_ACT, 1))) return MicErrCodec;
    ms(m, 20);
    if (!(wcd_write(m, W_AMP_STAT, 0x7f) && wcd_write(m, W_JACK_ACT, 0) && wcd_write(m, W_JACK_ACT, 1))) return MicErrCodec;
    ms(m, 30);
    if (!(wcd_update(m, W_JACK_GRP, 0xff, 0x02) && wcd_write(m, W_JACK_STAT, 0x7f))) return MicErrCodec;
    for (unsigned n = 0; n < 3; ++n) {
        if (!(wcd_write(m, W_SM_ACT(n), 0) && wcd_write(m, W_SM_ACT(n), 1))) return MicErrCodec;
        ms(m, 5);
        if (!wcd_write(m, W_SM_STAT(n), 0x7f)) return MicErrCodec;
    }
    return MicOk;
}

/* Data port 1 of the codec and port 1 of the master, the same in both banks: interval 1, offset 1, lane 0 (T96n recorded with these). */
static int ports(Mic *m)
{
    const uint8_t d = m->dev;
    uint8_t prepared = 0;
    int ok = swr_write(m, d, 0x102, 0) && swr_write(m, d, 0x103, 0);
    for (uint16_t bank = 0; bank <= 0x10 && ok; bank += 0x10)
        ok = swr_write(m, d, (uint16_t)(0x122 + bank), 1) && swr_write(m, d, (uint16_t)(0x123 + bank), 0) &&
             swr_write(m, d, (uint16_t)(0x124 + bank), 1) && swr_write(m, d, (uint16_t)(0x125 + bank), 0) &&
             swr_write(m, d, (uint16_t)(0x126 + bank), 0xff) && swr_write(m, d, (uint16_t)(0x128 + bank), 0) &&
             swr_write(m, d, (uint16_t)(0xe0 + bank), 1);
    ok = ok && swr_write(m, d, 0x105, 1);                       /* T92: prepare the channel before enabling it */
    for (unsigned i = 0; i < 20 && ok; ++i) {
        if (swr_read(m, d, 0x104, &prepared) && (prepared & 1)) break;
        us(m, 500);
    }
    for (uint16_t bank = 0; bank <= 0x10 && ok; bank += 0x10) ok = swr_write(m, d, (uint16_t)(0x120 + bank), 1);
    if (!ok) return MicErrPort;
    for (uint32_t bank = 0; bank < 2; ++bank) {
        put(m, MicSwr, 0x1124 + 0x40 * bank, 1u | 1u << 8 | 1u << 24);
        put(m, MicSwr, 0x1128 + 0x40 * bank, 0);
        put(m, MicSwr, 0x1134 + 0x40 * bank, 0xf0);
    }
    put(m, MicSwr, 0x112c, 0);
    /* T90: the codec leaves reset with another frame shape; a broadcast bank switch gives it the master's */
    const uint32_t frame = get(m, MicSwr, 0x101c);
    put(m, MicSwr, 0x105c, frame);
    if (!swr_write(m, 15, 0x70, (uint8_t)frame)) return MicErrPort;
    ms(m, 10);
    return MicOk;
}

int mic_init(Mic *m)
{
    m->ready = m->on = 0;
    m->dec = MIC_DECIMATOR;
    m->input = 1;
    m->act_ps = 0xff;
    pins_and_macros(m);
    int rc = master(m);
    if (!rc) rc = codec(m);
    if (!rc) rc = ports(m);
    if (!rc) m->ready = 1;
    return rc;
}

void mic_snapshot(Mic *m, uint32_t regs[16], uint8_t codec[16])
{
    const struct {uint8_t window; uint32_t offset;} at[16] = {{MicTx, 0x0}, {MicTx, 0x4}, {MicTx, TX_MUX}, {MicTx, TX_PATH}, {MicVa, 0x0},
        {MicVa, 0x4}, {MicVa, 0x80}, {MicSwr, 0x4}, {MicSwr, 0x101c}, {MicSwr, 0x1044}, {MicSwr, 0x104c}, {MicSwr, 0x200}, {MicSwr, 0x14},
        {MicSwr, 0x1090}, {MicLpi, 0}, {MicSlew, 0}};
    static const uint16_t plain[8] = {0x60, 0x70, 0x100, 0x104, 0x120, 0x130, 0x132, 0x134};
    static const uint32_t paged[8] = {W_SM0_USAGE, W_SM0_MICB, W_SM0_ACT_PS, W_ANA_TX_CH1, 0x40180592u, W_SLEEP_CTL, W_ANA_BIAS, W_TX_CH12_MUX};
    for (unsigned i = 0; i < 16; ++i) regs[i] = get(m, at[i].window, at[i].offset);
    for (unsigned i = 0; i < 8; ++i) if (!swr_read(m, m->dev, plain[i], &codec[i])) codec[i] = 0xee;
    for (unsigned i = 0; i < 8; ++i) if (!wcd_read(m, paged[i], &codec[8 + i])) codec[8 + i] = 0xee;
}

int mic_on(Mic *m)
{
    if (!m->ready) return MicErrNoCodec;
    if (m->on) return MicOk;
    m->on = 1;                          /* from here mic_off has something to undo */
    uint8_t act = 0xff;
    int ok = wcd_update(m, W_TX_CH12_MUX, 0x07, 0x01) && wcd_write(m, W_SM0_MICB, MICB_2V75);
    ms(m, 1);
    ok = ok && wcd_update(m, W_ANA_TX_CH1, 0x1f, 6) && wcd_update(m, W_SYS_USAGE, 0x0f, 0) && wcd_write(m, W_SM0_USAGE, 0x03) &&
         wcd_update(m, W_ANA_TX_CH2, 0x40, 0x40) && wcd_write(m, W_SM0_REQ_PS, PS_ON);
    us(m, 800);
    ok = ok && wcd_update(m, W_ANA_TX_CH2, 0x40, 0);
    for (unsigned i = 0; i < 20 && ok; ++i) {
        if (wcd_read(m, W_SM0_ACT_PS, &act) && act == 0) break;
        us(m, 500);
    }
    m->act_ps = act;
    if (!ok || act) {(void)mic_off(m); return ok ? MicErrPower : MicErrBus;}
    /* decimator: SWR_MIC0, 48 kHz, 150 Hz high-pass, the stock gain, muted */
    set(m, MicTx, TX_MUX, 0x0f, m->input);
    set(m, MicTx, TX_MUX + 4, 0x03, 1);
    set(m, MicTx, TX_PATH + 4, 3u << 5 | 3u << 1, 2u << 5);
    set(m, MicTx, TX_PATH + 0xc, 0xff, TX_VOLUME);
    set(m, MicTx, TX_PATH, PATH_RATE | PATH_MUTE | PATH_CLOCK, 4 | PATH_MUTE);
    set(m, MicTx, TX_PATH, 0, PATH_CLOCK);
    return MicOk;
}

int mic_select(Mic *m, unsigned dec, unsigned input)
{
    if (m->on || dec > 7 || !input || input > 12) return MicErrBus;
    m->dec = (uint8_t)dec;
    m->input = (uint8_t)input;
    return MicOk;
}

void mic_input(Mic *m, unsigned input)
{
    if (m->on && input && input <= 12) set(m, MicTx, TX_MUX, 0x0f, input);
}

void mic_unmute(Mic *m)
{
    if (m->on) set(m, MicTx, TX_PATH, PATH_MUTE, 0);
}

int mic_off(Mic *m)
{
    if (!m->on) return MicOk;
    set(m, MicTx, TX_PATH, 0, PATH_MUTE);
    set(m, MicTx, TX_PATH, PATH_CLOCK, 0);
    set(m, MicTx, TX_MUX, 0x0f, 0);
    /* every step is tried even when one before it failed */
    int ok = wcd_write(m, W_SM0_USAGE, 0);              /* wcd9378.c SND_SOC_DAPM_POST_PMD, ADC1 */
    ok = wcd_write(m, W_SM0_REQ_PS, PS_OFF) && ok;
    ms(m, 2);
    ok = wcd_write(m, W_SM0_MICB, 0) && ok;
    m->on = 0;
    if (!ok) m->ready = 0;              /* the bus is gone: do not start it again this boot */
    return ok ? MicOk : MicErrBus;
}
