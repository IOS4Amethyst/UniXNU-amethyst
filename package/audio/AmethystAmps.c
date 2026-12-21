/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* See AmethystAmps.h. Register facts are from Xiaomi's GPL driver as published in BluedMC-Amethyst/android_kernel_xiaomi_sm7635-modules
 * (xiaomi/aw882xx: aw882xx_pid_*_reg.h, aw882xx_device.c; xiaomi/aw882xx/fs19xx: fs1958.c, fsm_core.c, fsm-dev.h); no code is copied. */
#include "AmethystAmps.h"

/* AW882xx registers common to the six variants. */
#define AW_REG_ID 0x00u
#define AW_REG_SYSST 0x01u
#define AW_REG_SYSCTRL 0x04u
#define AW_REG_I2SCTRL 0x06u
#define AW_SOFT_RESET 0x55aau
#define AW_PWDN (1u << 0)
#define AW_AMPPD (1u << 1)
#define AW_CHSEL_SHIFT 10u
#define AW_CHSEL_MASK (3u << AW_CHSEL_SHIFT)
#define AW_CHSEL_LEFT 1u
#define AW_CHSEL_RIGHT 2u

/* hmute and i2sen: the "(SYSCTRL 0x04)" / "(SYSCTRL2 0x05)" / "(I2SCTRL1 0x06)" notes of each aw882xx_pid_<id>_reg.h. */
const AwVariant amp_aw_variants[6] = {
    {0x1852, 0x05, 4, 0x04, 6},
    {0x2013, 0x04, 8, 0x04, 6},
    {0x2032, 0x05, 4, 0x04, 6},
    {0x2055, 0x04, 8, 0x06, 13},
    {0x2071, 0x05, 4, 0x04, 6},
    {0x2113, 0x04, 8, 0x04, 6},
};

/* FS19xx (fs1958.c, fsm-dev.h). */
#define FS_REG_STATUS 0x00u
#define FS_REG_CHIPID 0x03u
#define FS_REG_OTPACC 0x0bu
#define FS_REG_CHIPINI 0x0eu
#define FS_REG_PWRCTRL 0x10u
#define FS_REG_SYSCTRL 0x11u
#define FS_REG_SPKCOEF 0x14u
#define FS_REG_AUDIOCTRL 0x16u
#define FS_REG_I2SCTRL 0x17u
#define FS_REG_DACCTRL 0x30u
#define FS_REG_TSCTRL 0x4cu
#define FS_REG_PLL1 0xa1u
#define FS_OTP_KEY 0xca91u
#define FS1945_ID 0x2900u
#define FS19XX_FAMILY 0x29u
#define FS1958_FAMILY 0x17u
#define FS_I2C_RETRY 5u
#define FS_SCENE_MUSIC 0x0001u
#define FS_DSC_SPK_INFO 1u
#define FS_DSC_REG_COMMON 2u
#define FS_DSC_REG_SCENES 3u
#define FS_INFO_SPK_TEMPR_COEF 1u
#define FS_HEADER_BYTES 28u          /* preset_header, packed */
#define FS_LIST_BYTES 40u            /* dev_list before its index, packed */

static uint16_t le16(const uint8_t *p) {return (uint16_t)(p[0] | p[1] << 8);}

static int rd(const AmpBus *b, Amp *a, uint8_t reg, uint16_t *v)
{
    if (b->read16(b->ctx, a->address, reg, v)) {a->error = AmpErrBus; return AmpErrBus;}
    return AmpOk;
}
static int wr(const AmpBus *b, Amp *a, uint8_t reg, uint16_t v)
{
    if (b->write16(b->ctx, a->address, reg, v)) {a->error = AmpErrBus; return AmpErrBus;}
    return AmpOk;
}
static int update(const AmpBus *b, Amp *a, uint8_t reg, uint16_t mask, uint16_t value)
{
    uint16_t v;
    if (rd(b, a, reg, &v)) return AmpErrBus;
    return wr(b, a, reg, (uint16_t)((v & ~mask) | (value & mask)));
}

int amp_identify(const AmpBus *bus, Amp *amp)
{
    uint16_t id = 0;
    amp->family = AmpNone;
    amp->aw = 0;
    amp->error = AmpOk;
    /* aw882xx_i2c_probe: a failed Awinic ID read still goes on to the FS1945 ID read (stock order). */
    const int awFailed = rd(bus, amp, AW_REG_ID, &id);
    for (unsigned i = 0; !awFailed && i < sizeof amp_aw_variants / sizeof *amp_aw_variants; ++i) {
        if (amp_aw_variants[i].id == id) {amp->family = AmpAw882xx; amp->id = id; amp->aw = &amp_aw_variants[i]; return AmpOk;}
    }
    if (rd(bus, amp, FS_REG_CHIPID, &id)) return AmpErrBus;
    amp->id = id;
    if (id == FS1945_ID || (id >> 8) == FS19XX_FAMILY || (id >> 8) == FS1958_FAMILY) {amp->family = AmpFs19xx; return AmpOk;}
    amp->error = AmpErrUnknown;
    return AmpErrUnknown;
}

int amp_aw_init(const AmpBus *bus, Amp *amp)
{
    if (amp->family != AmpAw882xx || !amp->aw) return AmpErrArgs;
    if (wr(bus, amp, AW_REG_ID, AW_SOFT_RESET)) return AmpErrBus;
    bus->sleep_ms(bus->ctx, 2);
    /* Powered down until the bit clock runs; the left or right sample of each frame. */
    if (update(bus, amp, AW_REG_SYSCTRL, AW_PWDN | AW_AMPPD, AW_PWDN | AW_AMPPD)) return AmpErrBus;
    return update(bus, amp, AW_REG_I2SCTRL, AW_CHSEL_MASK,
                  (uint16_t)((amp->right ? AW_CHSEL_RIGHT : AW_CHSEL_LEFT) << AW_CHSEL_SHIFT));
}

static int aw_power(const AmpBus *bus, Amp *amp, int on)
{
    const AwVariant *v = amp->aw;
    if (!on) {
        if (update(bus, amp, v->hmute_reg, (uint16_t)(1u << v->hmute_bit), (uint16_t)(1u << v->hmute_bit))) return AmpErrBus;
        if (update(bus, amp, v->i2sen_reg, (uint16_t)(1u << v->i2sen_bit), 0)) return AmpErrBus;
        if (update(bus, amp, AW_REG_SYSCTRL, AW_AMPPD, AW_AMPPD)) return AmpErrBus;
        return update(bus, amp, AW_REG_SYSCTRL, AW_PWDN, AW_PWDN);
    }
    if (update(bus, amp, AW_REG_SYSCTRL, AW_PWDN, 0)) return AmpErrBus;
    bus->sleep_ms(bus->ctx, 2);
    if (update(bus, amp, AW_REG_SYSCTRL, AW_AMPPD, 0)) return AmpErrBus;
    bus->sleep_ms(bus->ctx, 1);
    if (update(bus, amp, v->i2sen_reg, (uint16_t)(1u << v->i2sen_bit), (uint16_t)(1u << v->i2sen_bit))) return AmpErrBus;
    return update(bus, amp, v->hmute_reg, (uint16_t)(1u << v->hmute_bit), 0);
}

/* ---- FS19xx preset (fsm-dev.h, all little-endian and packed) ----
 * preset_header: version, customer[8], project[8], date (u32), size, crc16, ndev; then ndev fsm_index {offset, type} (offset from the
 * file start). dev_list: preset_ver, project[8], customer[8], date, data_len, crc16, len, bus, addr, dev_type, npreset, reg_scenes,
 * eq_scenes, then len fsm_index (offset from that index array). reg_comm: len, reg_unit[len]; reg_scene: len, {scene, reg_unit}[len];
 * reg_unit: a word of addr (bits 7:0), pos (11:8), len (15:12), then the value. */
static uint16_t crc16(const uint8_t *p, size_t words)
{
    uint16_t crc = 0;
    for (size_t i = 0; i < 2 * words; ++i) {
        crc ^= p[i];
        for (unsigned b = 0; b < 8; ++b) crc = (crc & 1) ? (uint16_t)((crc >> 1) ^ 0xa001u) : (uint16_t)(crc >> 1);
    }
    return crc;
}

int amp_fs_preset_valid(const uint8_t *preset, size_t size)
{
    if (!preset || size < FS_HEADER_BYTES || size > 0xffff) return AmpErrPreset;
    if (le16(preset + 22) != size) return AmpErrPreset;
    /* fsm_parse_preset: (size - sizeof header + 2) / 2 words from &hdr.ndev */
    if (crc16(preset + 26, (size - FS_HEADER_BYTES + 2) / 2) != le16(preset + 24)) return AmpErrPreset;
    const uint16_t ndev = le16(preset + 26);
    if (!ndev || FS_HEADER_BYTES + 4u * ndev > size) return AmpErrPreset;
    return AmpOk;
}

const uint8_t *amp_fs_preset_list(const uint8_t *preset, size_t size, uint8_t address)
{
    if (amp_fs_preset_valid(preset, size)) return 0;
    const uint16_t ndev = le16(preset + 26);
    for (uint16_t i = 0; i < ndev; ++i) {
        const uint16_t offset = le16(preset + FS_HEADER_BYTES + 4u * i), type = le16(preset + FS_HEADER_BYTES + 4u * i + 2);
        if (type != 0 || (size_t)offset + FS_LIST_BYTES > size) continue;
        const uint8_t *list = preset + offset;
        const uint16_t entries = le16(list + 26);
        if ((size_t)offset + FS_LIST_BYTES + 4u * entries > size) continue;
        if (le16(list + 30) == address) return list;
    }
    return 0;
}

/* The block of one type in a device list (fsm_get_data_list), bounded by the preset's end. */
static const uint8_t *fs_block(const uint8_t *list, const uint8_t *end, uint16_t type)
{
    const uint8_t *index = list + FS_LIST_BYTES;
    const uint16_t entries = le16(list + 26);
    for (uint16_t i = 0; i < entries; ++i) {
        if (le16(index + 4u * i + 2) != type) continue;
        const uint8_t *block = index + le16(index + 4u * i);
        return block + 2 <= end ? block : 0;
    }
    return 0;
}

/* fsm_reg_update_bits / fsm_reg_case. */
static int fs_reg_unit(const AmpBus *bus, Amp *amp, const uint8_t *unit)
{
    const uint16_t word = le16(unit), value = le16(unit + 2);
    const uint8_t reg = (uint8_t)(word & 0xff), pos = (uint8_t)((word >> 8) & 0xf), len = (uint8_t)(word >> 12);
    if (pos == 0xf && len) {
        if (len == 1) {bus->sleep_ms(bus->ctx, value); return AmpOk;}
        if (len == 2) {
            /* wait until (register >> pos) & ~mask equals val, 35 tries 1 ms apart (the driver's own test, kept as written) */
            const uint8_t wval = (uint8_t)(value & 0xff), wpos = (uint8_t)((value >> 8) & 0xf), wlen = (uint8_t)(value >> 12);
            if (wlen >= 8) return AmpErrPreset;
            const uint16_t mask = (uint16_t)((1u << (wlen + 1)) - 1);
            for (unsigned i = 0; i < 35; ++i) {
                uint16_t v;
                bus->sleep_ms(bus->ctx, 1);
                if (rd(bus, amp, reg, &v)) return AmpErrBus;
                if ((uint16_t)((v >> wpos) & ~mask) == wval) break;
            }
        }
        return AmpOk;
    }
    amp->fs_regs++;
    if (pos == 0 && len == 15) return wr(bus, amp, reg, value);
    const uint16_t mask = (uint16_t)(((1u << (len + 1)) - 1) << pos);
    return update(bus, amp, reg, mask, (uint16_t)(value << pos));
}

static int fs_tables(const AmpBus *bus, Amp *amp, const uint8_t *end)
{
    const uint8_t *comm = fs_block(amp->fs_list, end, FS_DSC_REG_COMMON);
    if (comm) {
        const uint16_t n = le16(comm);
        if (comm + 2 + 4u * n > end) return AmpErrPreset;
        for (uint16_t i = 0; i < n; ++i) if (fs_reg_unit(bus, amp, comm + 2 + 4u * i)) return amp->error ? amp->error : AmpErrPreset;
    }
    const uint8_t *scenes = fs_block(amp->fs_list, end, FS_DSC_REG_SCENES);
    if (scenes) {
        const uint16_t n = le16(scenes);
        if (scenes + 2 + 6u * n > end) return AmpErrPreset;
        for (uint16_t i = 0; i < n; ++i) {
            const uint8_t *u = scenes + 2 + 6u * i;
            if (!(le16(u) & FS_SCENE_MUSIC)) continue;
            if (fs_reg_unit(bus, amp, u + 2)) return amp->error ? amp->error : AmpErrPreset;
        }
    }
    return AmpOk;
}

int amp_fs_init(const AmpBus *bus, Amp *amp, const uint8_t *preset, size_t size)
{
    if (amp->family != AmpFs19xx) return AmpErrArgs;
    amp->fs_list = amp_fs_preset_list(preset, size, amp->address);
    if (!amp->fs_list) {amp->error = preset ? AmpErrPreset : AmpErrNoPreset; return amp->error;}
    /* fs19xx_i2c_reset */
    unsigned i;
    for (i = 0; i < FS_I2C_RETRY; ++i) {
        uint16_t v = 0;
        if (wr(bus, amp, FS_REG_PWRCTRL, 0x0002)) return AmpErrBus;
        (void)rd(bus, amp, FS_REG_PWRCTRL, &v);
        bus->sleep_ms(bus->ctx, 15);
        if (wr(bus, amp, FS_REG_PWRCTRL, 0x0001) || rd(bus, amp, FS_REG_CHIPINI, &v)) return AmpErrBus;
        if (v == 0x0003 || v == 0x0300) break;
    }
    if (i == FS_I2C_RETRY) {amp->error = AmpErrReset; return AmpErrReset;}
    /* SPKCOEF = the speaker's temperature coefficient << 1 (fsm_init_info, fs19xx_reg_init) */
    const uint8_t *end = preset + size, *info = fs_block(amp->fs_list, end, FS_DSC_SPK_INFO);
    uint16_t tcoef = 0;
    if (info && le16(info) > FS_INFO_SPK_TEMPR_COEF && info + 2 + 2u * (FS_INFO_SPK_TEMPR_COEF + 1) <= end)
        tcoef = le16(info + 2 + 2u * FS_INFO_SPK_TEMPR_COEF);
    if (wr(bus, amp, FS_REG_SPKCOEF, (uint16_t)(tcoef << 1))) return AmpErrBus;
    const int rc = fs_tables(bus, amp, end);
    if (rc) {amp->error = rc; return rc;}
    /* fsm_swap_channel at 0 degrees: CHS12 (I2SCTRL bits 4:3) 1 left (the top amplifier, LTOP), 2 right */
    return update(bus, amp, FS_REG_I2SCTRL, 3u << 3, (uint16_t)((amp->right ? 2u : 1u) << 3));
}

int amp_fs_pll(uint32_t bclk, uint16_t out[3])
{
    static const struct {uint32_t bclk; uint16_t c1, c2, c3;} table[] = {
        {256000, 0x0260, 0x0540, 0x0001}, {512000, 0x0260, 0x0540, 0x0002}, {1024000, 0x0260, 0x0540, 0x0004},
        {1024032, 0x0160, 0x0380, 0x0004}, {1411200, 0x0260, 0x0460, 0x0005}, {1536000, 0x0260, 0x0540, 0x0006},
        {2048032, 0x0160, 0x0380, 0x0008}, {2822400, 0x0260, 0x0460, 0x000a}, {3072000, 0x0260, 0x0540, 0x000c},
        {6144000, 0x0260, 0x0540, 0x0018}, {12288000, 0x0260, 0x02a0, 0x0018},
    };
    for (unsigned i = 0; i < sizeof table / sizeof *table; ++i) {
        if (table[i].bclk == bclk) {out[0] = table[i].c1; out[1] = table[i].c2; out[2] = table[i].c3; return 1;}
    }
    return 0;
}

static int fs_rate_bits(uint32_t rate)
{
    static const struct {uint32_t rate; uint8_t bits;} table[] = {
        {8000, 0x1}, {16000, 0x3}, {32000, 0x7}, {44100, 0x8}, {48000, 0x9}, {88200, 0xa}, {96000, 0xb},
    };
    for (unsigned i = 0; i < sizeof table / sizeof *table; ++i) if (table[i].rate == rate) return table[i].bits;
    return -1;
}

static int fs_power(const AmpBus *bus, Amp *amp, int on, uint32_t bclk, uint32_t rate, uint8_t volume)
{
    if (!on) {
        /* fs19xx_shut_down */
        if (wr(bus, amp, FS_REG_DACCTRL, 0x0310) || wr(bus, amp, FS_REG_PWRCTRL, 0x0001)) return AmpErrBus;
        bus->sleep_ms(bus->ctx, 35);
        return wr(bus, amp, FS_REG_SYSCTRL, 0x0000);
    }
    uint16_t pll[3];
    const int ssr = fs_rate_bits(rate);
    if (ssr < 0 || !amp_fs_pll(bclk, pll)) {amp->error = AmpErrPll; return AmpErrPll;}
    /* fs19xx_config_i2s: I2SSR (bits 15:12) and the data output enable (bit 11) */
    if (update(bus, amp, FS_REG_I2SCTRL, 0xf000u | 1u << 11, (uint16_t)((unsigned)ssr << 12 | 1u << 11))) return AmpErrBus;
    /* fs19xx_config_pll, behind the OTP access key */
    if (wr(bus, amp, FS_REG_OTPACC, FS_OTP_KEY)) return AmpErrBus;
    for (unsigned i = 0; i < 3; ++i) if (wr(bus, amp, (uint8_t)(FS_REG_PLL1 + i), pll[i])) return AmpErrBus;
    if (wr(bus, amp, FS_REG_OTPACC, 0)) return AmpErrBus;
    if (wr(bus, amp, FS_REG_SYSCTRL, 0x00ef) || wr(bus, amp, FS_REG_PWRCTRL, 0x0000)) return AmpErrBus;
    /* fsm_config_vol: the 8-bit volume in bits 15:8 of 0x16 */
    if (update(bus, amp, FS_REG_AUDIOCTRL, 0xff00u, (uint16_t)(volume << 8))) return AmpErrBus;
    if (wr(bus, amp, FS_REG_DACCTRL, 0x0210)) return AmpErrBus;
    bus->sleep_ms(bus->ctx, 10);
    /* the music scene keeps temperature sensing on (TSEN, bit 3) */
    return update(bus, amp, FS_REG_TSCTRL, 1u << 3, 1u << 3);
}

int amp_power(const AmpBus *bus, Amp *amp, int on, uint32_t bclk, uint32_t rate, uint8_t volume)
{
    int rc;
    if (amp->family == AmpAw882xx) rc = aw_power(bus, amp, on);
    else if (amp->family == AmpFs19xx && amp->fs_list) rc = fs_power(bus, amp, on, bclk, rate, volume);
    else return AmpErrArgs;
    if (!rc) amp->powered = on ? 1 : 0;
    return rc;
}

int amp_read_status(const AmpBus *bus, Amp *amp)
{
    if (amp->family == AmpAw882xx) return rd(bus, amp, AW_REG_SYSST, &amp->status);
    if (amp->family == AmpFs19xx) return rd(bus, amp, FS_REG_STATUS, &amp->status);
    return AmpErrArgs;
}
