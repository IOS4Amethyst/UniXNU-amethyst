/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host checks for the amethyst speaker path's pure code: AmethystAmps.c against a register model of each amplifier family, and the
 * AudioReach TDM and WSA I2S packets. Usage: audio_host <synthetic fs19xx.fsm> (scripts/check-amethyst-audio-host.py writes it). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "AmethystAmps.h"
#include "ShengAudioReach.h"
#include "ShengGpr.h"

static int failures;
#define CHECK(c) do {if (!(c)) {fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); failures++;}} while (0)

typedef struct {
    uint16_t regs[2][256];
    uint8_t written[2][256];
    unsigned writes, reads, slept;
    uint8_t log_reg[512];
    uint16_t log_val[512];
    unsigned log_n;
    int chipini_after_reset;
} Model;

static int slot(uint8_t address) {return address == AMP_ADDRESS_TOP ? 0 : address == AMP_ADDRESS_BOTTOM ? 1 : -1;}
static int mread(void *ctx, uint8_t address, uint8_t reg, uint16_t *value)
{
    Model *m = ctx;
    const int s = slot(address);
    if (s < 0) return -1;
    m->reads++;
    *value = m->regs[s][reg];
    return 0;
}
static int mwrite(void *ctx, uint8_t address, uint8_t reg, uint16_t value)
{
    Model *m = ctx;
    const int s = slot(address);
    if (s < 0) return -1;
    m->writes++;
    if (s == 0 && m->log_n < 512) {m->log_reg[m->log_n] = reg; m->log_val[m->log_n] = value; m->log_n++;}
    m->regs[s][reg] = value;
    m->written[s][reg] = 1;
    /* the FS reset: PWRCTRL 1 after 2 leaves CHIPINI "init finished" */
    if (reg == 0x10 && value == 0x0001 && m->chipini_after_reset) m->regs[s][0x0e] = 0x0003;
    return 0;
}
static void msleep(void *ctx, uint32_t ms) {((Model *)ctx)->slept += ms;}

static void test_aw(void)
{
    for (unsigned v = 0; v < 6; ++v) {
        Model m = {0};
        AmpBus bus = {mread, mwrite, msleep, &m};
        const AwVariant *var = &amp_aw_variants[v];
        for (int s = 0; s < 2; ++s) {
            m.regs[s][0x00] = var->id;
            m.regs[s][0x04] = 0x4003;
            m.regs[s][0x06] = 0x14e8;      /* reset value: left channel, 48 kHz, 64 fs, 32 bits */
            m.regs[s][var->hmute_reg] |= (uint16_t)(1u << var->hmute_bit);
        }
        Amp top = {.address = AMP_ADDRESS_TOP, .right = 0}, bottom = {.address = AMP_ADDRESS_BOTTOM, .right = 1};
        CHECK(amp_identify(&bus, &top) == AmpOk && top.family == AmpAw882xx && top.aw == var);
        CHECK(amp_identify(&bus, &bottom) == AmpOk && bottom.family == AmpAw882xx);
        CHECK(amp_aw_init(&bus, &top) == AmpOk && amp_aw_init(&bus, &bottom) == AmpOk);
        CHECK(m.log_reg[0] == 0x00 && m.log_val[0] == 0x55aa);
        CHECK(((m.regs[0][0x06] >> 10) & 3) == 1 && ((m.regs[1][0x06] >> 10) & 3) == 2);
        CHECK((m.regs[0][0x06] & 0x03ff) == 0x00e8);          /* rate, bclk and width left as they were */
        CHECK((m.regs[0][0x04] & 3) == 3);                    /* powered down after init */
        CHECK(amp_power(&bus, &top, 1, 3072000, 48000, 0xff) == AmpOk && top.powered);
        CHECK((m.regs[0][0x04] & 3) == 0);
        CHECK(!(m.regs[0][var->hmute_reg] & (1u << var->hmute_bit)));
        CHECK(m.regs[0][var->i2sen_reg] & (1u << var->i2sen_bit));
        CHECK(amp_power(&bus, &top, 0, 0, 0, 0) == AmpOk && !top.powered);
        CHECK((m.regs[0][0x04] & 3) == 3 && (m.regs[0][var->hmute_reg] & (1u << var->hmute_bit)));
    }
    /* an unknown part */
    Model m = {0};
    AmpBus bus = {mread, mwrite, msleep, &m};
    m.regs[0][0x00] = 0x1234;
    m.regs[0][0x03] = 0x5555;
    Amp a = {.address = AMP_ADDRESS_TOP};
    CHECK(amp_identify(&bus, &a) == AmpErrUnknown && a.family == AmpNone);
    Amp missing = {.address = 0x50};
    CHECK(amp_identify(&bus, &missing) == AmpErrBus);
}

static void test_fs(const uint8_t *preset, size_t size)
{
    Model m = {0};
    m.chipini_after_reset = 1;
    AmpBus bus = {mread, mwrite, msleep, &m};
    for (int s = 0; s < 2; ++s) {
        m.regs[s][0x00] = 0x0000;           /* AW id register reads as no AW part */
        m.regs[s][0x03] = 0x2900;           /* FS1945 */
        m.regs[s][0x17] = 0x0000;
        m.regs[s][0x16] = 0x00c0;
        m.regs[s][0x40] = 0x00f0;
    }
    CHECK(amp_fs_preset_valid(preset, size) == AmpOk);
    uint8_t *bad = malloc(size);
    memcpy(bad, preset, size);
    bad[size - 1] ^= 1;
    CHECK(amp_fs_preset_valid(bad, size) == AmpErrPreset);
    free(bad);
    CHECK(amp_fs_preset_list(preset, size, 0x34) && amp_fs_preset_list(preset, size, 0x35) && !amp_fs_preset_list(preset, size, 0x36));

    Amp top = {.address = AMP_ADDRESS_TOP, .right = 0}, bottom = {.address = AMP_ADDRESS_BOTTOM, .right = 1};
    CHECK(amp_identify(&bus, &top) == AmpOk && top.family == AmpFs19xx && top.id == 0x2900);
    CHECK(amp_identify(&bus, &bottom) == AmpOk && bottom.family == AmpFs19xx);
    Amp none = top;
    CHECK(amp_fs_init(&bus, &none, 0, 0) == AmpErrNoPreset);
    CHECK(amp_fs_init(&bus, &top, preset, size) == AmpOk);
    CHECK(amp_fs_init(&bus, &bottom, preset, size) == AmpOk);
    /* the synthetic preset (scripts/check-amethyst-audio-host.py): tcoef 0x21 (top) / 0x22 (bottom); common: 0x20 = 0x1234 (whole), 0x40 bits
     * 3:2 = 2; scenes: music 0x21 = 0xbeef, scene 2 (not music) 0x22 = 0xdead, a 5 ms delay */
    CHECK(m.regs[0][0x14] == 0x42 && m.regs[1][0x14] == 0x44);
    CHECK(m.regs[0][0x20] == 0x1234 && m.regs[1][0x20] == 0x4321);
    CHECK(m.regs[0][0x40] == 0x00f8);
    CHECK(m.regs[0][0x21] == 0xbeef && !m.written[0][0x22]);
    CHECK(top.fs_regs == 3);
    CHECK(((m.regs[0][0x17] >> 3) & 3) == 1 && ((m.regs[1][0x17] >> 3) & 3) == 2);
    CHECK(m.slept >= 15 + 5);
    m.log_n = 0;
    CHECK(amp_power(&bus, &top, 1, 3072000, 48000, 0xe0) == AmpOk);
    CHECK((m.regs[0][0x17] >> 12) == 9 && (m.regs[0][0x17] & (1u << 11)));
    CHECK(m.regs[0][0xa1] == 0x0260 && m.regs[0][0xa2] == 0x0540 && m.regs[0][0xa3] == 0x000c);
    CHECK(m.regs[0][0x0b] == 0);
    int keyed = 0;
    for (unsigned i = 0; i < m.log_n; ++i) if (m.log_reg[i] == 0x0b && m.log_val[i] == 0xca91) keyed = 1;
    CHECK(keyed);
    CHECK(m.regs[0][0x11] == 0x00ef && m.regs[0][0x10] == 0x0000 && m.regs[0][0x30] == 0x0210);
    CHECK(m.regs[0][0x16] == 0xe0c0);
    CHECK(amp_power(&bus, &top, 1, 1234567, 48000, 0xff) == AmpErrPll);
    CHECK(amp_power(&bus, &top, 0, 0, 0, 0) == AmpOk && m.regs[0][0x10] == 0x0001 && m.regs[0][0x11] == 0);
    uint16_t pll[3];
    CHECK(amp_fs_pll(12288000, pll) && pll[1] == 0x02a0);
}

static uint32_t le32(const uint8_t *p) {return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;}
static uint16_t le16(const uint8_t *p) {return (uint16_t)(p[0] | p[1] << 8);}

/* Finds the parameter block (module instance iid, param id) in an APM packet and returns its body. */
static const uint8_t *param(const uint8_t *packet, uint32_t n, uint32_t iid, uint32_t id, uint32_t *size)
{
    for (uint32_t at = 24 + 16; at + 16 <= n;) {
        const uint32_t piid = le32(packet + at), pid = le32(packet + at + 4), psize = le32(packet + at + 8);
        if (piid == iid && pid == id) {*size = psize; return packet + at + 16;}
        at += 16 + ((psize + 7) & ~7u);
    }
    return 0;
}

static void test_audioreach(void)
{
    uint8_t b[512];
    uint32_t n = ar_open_speaker_tdm_device(b, sizeof b, 0x2001, 7);
    CHECK(n > 0);
    uint32_t size = 0;
    const uint8_t *mods = param(b, n, AR_APM_IID, 0x08001002u, &size);
    CHECK(mods && le32(mods) == 1 && le32(mods + 12) == 1 && le32(mods + 16) == AR_MOD_TDM_SINK && le32(mods + 20) == AR_IID_SPEAKER_I2S);

    const ArFormat f = {48000, 16, 2};
    const ArTdm tdm = {AR_LPAIF_WSA, 0, 0x3, 4, 16, AR_TDM_SYNC_SHORT_BIT, 0, 1, 2};
    n = ar_config_speaker_tdm(b, sizeof b, 0x2001, 8, &f, &tdm);
    CHECK(n > 0 && le32(b + 20) == AR_OP_SET_CFG);
    const uint8_t *t = param(b, n, AR_IID_SPEAKER_I2S, 0x0800101Bu, &size);
    CHECK(t && size == 32);
    if (t) {
        CHECK(le32(t) == 2 && le32(t + 4) == 0 && le16(t + 8) == 1 && le16(t + 10) == 1);
        CHECK(le32(t + 12) == 3 && le16(t + 16) == 4 && le16(t + 18) == 16);
        CHECK(le16(t + 20) == 0 && le16(t + 22) == 0 && le16(t + 24) == 1 && le16(t + 26) == 0);
    }
    const uint8_t *lane = param(b, n, AR_IID_SPEAKER_I2S, 0x0800106Au, &size);   /* stock's TDM sink: 2, and {0, 0, 4, 0} */
    CHECK(lane && le32(lane) == 2);
    const uint8_t *extra = param(b, n, AR_IID_SPEAKER_I2S, 0x0800113Cu, &size);
    CHECK(extra && size == 16 && le32(extra) == 0 && le32(extra + 4) == 0 && le32(extra + 8) == 4 && le32(extra + 12) == 0);
    const uint8_t *mf = param(b, n, AR_IID_SPEAKER_I2S, 0x08001017u, &size);
    CHECK(mf && le32(mf) == 48000 && le16(mf + 4) == 16 && le16(mf + 6) == 2);

    const ArI2s i2s = {0, AR_I2S_SD0, 0, AR_LPAIF_WSA};
    const ArFormat wide = {48000, 32, 2};
    n = ar_config_speaker_device(b, sizeof b, 0x2001, 9, &wide, &i2s);
    const uint8_t *p = param(b, n, AR_IID_SPEAKER_I2S, 0x08001019u, &size);
    CHECK(p && le32(p) == AR_LPAIF_WSA && le32(p + 4) == 0 && le16(p + 8) == AR_I2S_SD0 && le16(p + 10) == 1);
}

/* A returned capture buffer as the phone answered in kaud91: the word after the size is a rising count, not an offset into the buffer. */
static void test_read_done(void)
{
    const uint32_t words[] = {0, 0xe6209a40u, 1, 0xb0a68198u, 960, 0x3b93d96u, 0};
    uint8_t packet[GPR_MAX_PACKET];
    GprPacket q = {0};
    q.dst_domain = GPR_DOMAIN_APPS; q.src_domain = GPR_DOMAIN_ADSP; q.token = 0x01000007; q.opcode = AR_OP_READ_DONE;
    const uint32_t n = gpr_encode(packet, sizeof packet, &q, words, sizeof words);
    ArAnswer a;
    CHECK(n && ar_parse(packet, n, &a) == ArReadDone);
    CHECK(a.status == 0 && a.address == 0x1e6209a40ull && a.handle == 0xb0a68198u && a.token == 0x01000007);
    CHECK(a.data_bytes == 960 && a.offset == 0 && a.stamp == 0x3b93d96u);
}
int main(int argc, char **argv)
{
    if (argc != 2) {fprintf(stderr, "usage: %s fs19xx.fsm\n", argv[0]); return 2;}
    FILE *fp = fopen(argv[1], "rb");
    if (!fp) {perror(argv[1]); return 2;}
    static uint8_t preset[65536];
    const size_t size = fread(preset, 1, sizeof preset, fp);
    fclose(fp);
    test_aw();
    test_fs(preset, size);
    test_audioreach();
    test_read_done();
    if (failures) {fprintf(stderr, "%d checks failed\n", failures); return 1;}
    printf("PASS: AW882xx (6 variants), FS19xx preset and power, AudioReach TDM and WSA I2S packets\n");
    return 0;
}
