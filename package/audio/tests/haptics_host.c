/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host test for AmethystHaptics.c: a register model of the AW8697, AW86927 and SIH6887 (register file, RAM behind a data port that
 * advances one address per byte while RAMINIT is on, a play state that goes to standby when GO is cleared) and checks of each part's
 * identification, settings, library upload and loop playback. Built and run by scripts/check-amethyst-haptics-host.py. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "AmethystHaptics.h"

#define CHECK(c) do {if (!(c)) {fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); exit(1);}} while (0)

typedef struct {
    int family;                 /* the part fitted, HAP_* */
    uint8_t address;
    uint8_t reg[256];
    uint8_t ram[8192];
    uint32_t ram_at;
    int playing, max_write, writes, wrong_address;
    uint8_t flip_read;          /* corrupts what the data port reads back */
    uint8_t cont_reads;         /* AW86927: how often a tracked drive ran */
    uint16_t adc[4], period;    /* codes by DET_SEQ0 input; F_LRA_F0 */
    uint8_t ram_init_reg, ram_init_bit, addr_h, port, go_reg, state_reg;
} Model;

static int raminit(Model *m) {return (m->reg[m->ram_init_reg] & m->ram_init_bit) != 0;}

static void model_reset(Model *m, int family) {
    memset(m, 0, sizeof *m);
    m->family = family;
    switch (family) {
    case HAP_AW8697:
        m->address = 0x5a; m->reg[0x00] = 0x97; m->ram_init_reg = 0x04; m->ram_init_bit = 1u << 5; m->addr_h = 0x40; m->port = 0x42;
        m->go_reg = 0x05; m->state_reg = 0x46; m->reg[0x04] = 0x01;
        break;
    case HAP_AW86927:
        m->address = 0x5a; m->reg[0x00] = 0x00; m->reg[0x57] = 0x92; m->reg[0x58] = 0x70; m->ram_init_reg = 0x45; m->ram_init_bit = 1u << 2;
        m->addr_h = 0x40; m->port = 0x42; m->go_reg = 0x09; m->state_reg = 0x3f;
        break;
    case HAP_SIH688X:
        m->address = 0x6b; m->reg[0x00] = 0x87; m->ram_init_reg = 0x04; m->ram_init_bit = 1u << 7; m->addr_h = 0x28; m->port = 0x2a;
        m->go_reg = 0x0f; m->state_reg = 0x0e; m->reg[0x0e] = 1;
        break;
    }
}

static int m_read(void *ctx, uint8_t address, uint8_t reg, uint8_t *value) {
    Model *m = ctx;
    if (!m->family || address != m->address) return -1;
    if (reg == m->port && raminit(m)) {*value = (uint8_t)(m->ram[m->ram_at++ % sizeof m->ram] ^ m->flip_read); return 0;}
    if (reg == m->state_reg) {
        if (m->family == HAP_SIH688X) *value = m->playing ? 0 : 1;
        else *value = m->playing ? 7 : 0;
        return 0;
    }
    *value = m->reg[reg];
    return 0;
}

static int m_write(void *ctx, uint8_t address, const uint8_t *bytes, uint32_t length) {
    Model *m = ctx;
    if (length < 2 || length > 8) return -1;
    if ((int)length > m->max_write) m->max_write = (int)length;
    if (!m->family || address != m->address) {m->wrong_address++; return -1;}
    m->writes++;
    const uint8_t reg = bytes[0];
    if (reg == m->port) {
        CHECK(raminit(m));
        for (uint32_t i = 1; i < length; ++i) m->ram[m->ram_at++ % sizeof m->ram] = bytes[i];
        return 0;
    }
    CHECK(length == 2);
    const uint8_t v = bytes[1];
    m->reg[reg] = v;
    if (m->family == HAP_AW86927 && reg == 0x4d && (v & 3) == 1) {
        CHECK(raminit(m) && !m->playing);
        const uint16_t code = m->adc[(m->reg[0x4e] >> 3) & 3];
        m->reg[0x4f] = (uint8_t)(code >> 8);
        m->reg[0x50] = (uint8_t)code;
    }
    if (reg == m->addr_h + 1) m->ram_at = (uint32_t)((m->reg[m->addr_h] & (m->family == HAP_SIH688X ? 0xff : 0x1f)) << 8 | v);
    if (reg == m->go_reg) {
        if (m->family == HAP_AW86927 && (v & 1) && (m->reg[0x08] & 3) == 2) {
            /* the tracked drive: trim off, detection, tracking and brake on; it ends by itself and leaves the measured period */
            CHECK(m->reg[0x79] == 0 && (m->reg[0x18] & 0x20) && (m->reg[0x1d] & 0x80) && (m->reg[0x08] & 4) && !(m->reg[0x06] & 0x80));
            m->reg[0x25] = m->reg[0x27] = (uint8_t)(m->period >> 8);
            m->reg[0x26] = m->reg[0x28] = (uint8_t)m->period;
            m->cont_reads++;
            m->reg[reg] = 0;
            return 0;
        }
        if (m->family == HAP_AW86927) {if (v & 1) m->playing = 1; if (v & 2) m->playing = 0; m->reg[reg] = 0;}
        else m->playing = (v & 1) != 0;
    }
    return 0;
}

static void m_sleep(void *ctx, uint32_t ms) {(void)ctx; (void)ms;}

/* A library: checksum, base 0x0800 (the stock files' base), then size image bytes. */
static uint8_t *library(size_t image, size_t *size) {
    *size = image + 4;
    uint8_t *d = calloc(1, *size);
    d[2] = 0x08; d[3] = 0x00;
    for (size_t i = 0; i < image; ++i) d[4 + i] = (uint8_t)(i * 37 + 11);
    uint16_t sum = 0;
    for (size_t i = 2; i < *size; ++i) sum = (uint16_t)(sum + d[i]);
    d[0] = (uint8_t)(sum >> 8); d[1] = (uint8_t)sum;
    return d;
}

static void part(int family) {
    Model m;
    model_reset(&m, family);
    const HapBus bus = {m_read, m_write, m_sleep, &m};
    Hap h;
    CHECK(hap_identify(&bus, &h) == 0);
    CHECK(h.family == family && h.address == m.address);
    CHECK(h.id == (family == HAP_AW8697 ? 0x97 : family == HAP_AW86927 ? 0x9270 : 0x87));
    CHECK(m.reg[0x00] == 0xaa);   /* soft reset */
    CHECK(hap_init(&bus, &h) == 0);
    switch (family) {
    case HAP_AW8697:
        CHECK(((m.reg[0x2e] >> 5) & 3) == 2 && m.reg[0x31] == 48 && m.reg[0x32] == 235 && m.reg[0x33] == 212);
        CHECK(m.reg[0x4d] == 26 && m.reg[0x5d] == 104 && ((m.reg[0x3a] >> 1) & 31) == 14 && ((m.reg[0x35] >> 2) & 3) == 3);
        CHECK(m.reg[0x04] & 1);   /* standby */
        break;
    case HAP_AW86927:
        CHECK((m.reg[0x06] & 0x7f) == 95 && ((m.reg[0x72] >> 4) & 15) == 8 && m.reg[0x5b] == 0 && !(m.reg[0x08] & 0x14));
        CHECK((m.reg[0x46] & 1) && m.reg[0x47] == 0x5a && m.reg[0x48] == 0xa0 && (m.reg[0x4a] & 0x80) && (m.reg[0x71] & 0x80) && (m.reg[0x74] & 0x80));
        CHECK(m.reg[0x21] == 8 && m.reg[0x24] == 0x62 && m.reg[0x1c] == 0x58 && (m.reg[0x4e] & 7) == 4);
        break;
    case HAP_SIH688X:
        CHECK(m.reg[0x43] == 96 && ((m.reg[0x45] >> 5) & 7) == 2 && ((m.reg[0x45] >> 1) & 7) == 3 && ((m.reg[0x46] >> 5) & 3) == 2);
        CHECK(m.reg[0x04] & 0x40);
        break;
    }

    size_t size;
    uint8_t *lib = library(5000, &size);
    CHECK(hap_ram_valid(lib, size) == 0);
    lib[100] ^= 1;
    CHECK(hap_ram_valid(lib, size) != 0);
    lib[100] ^= 1;
    CHECK(hap_play(&bus, &h, 64) != 0 && h.error == HAP_ERR_RAM);   /* nothing loaded yet */
    CHECK(hap_load_ram(&bus, &h, lib, size) == 0);
    CHECK(h.ram_bytes == 5000 && h.base == 0x0800);
    CHECK(memcmp(m.ram + 0x0800, lib + 4, 5000) == 0);
    CHECK(!raminit(&m));
    CHECK(m.max_write <= 8);
    switch (family) {
    case HAP_AW8697:
        CHECK(m.reg[0x21] == 0x08 && m.reg[0x22] == 0x00 && m.reg[0x23] == 0x02 && m.reg[0x24] == 0x00 && m.reg[0x25] == 0x06 && m.reg[0x26] == 0x00);
        break;
    case HAP_AW86927:
        /* base 0x800: AE = 0x400 (high nibble 4 in 7:4), AF = 0x600 (6 in 3:0) */
        CHECK((m.reg[0x2d] & 0x1f) == 0x08 && m.reg[0x2e] == 0x00 && m.reg[0x2f] == 0x46 && m.reg[0x30] == 0x00 && m.reg[0x31] == 0x00);
        break;
    case HAP_SIH688X:
        CHECK(m.reg[0x20] == 0x08 && m.reg[0x21] == 0x00 && m.reg[0x22] == 0x00 && m.reg[0x23] == 0x00 && m.reg[0x24] == 0x64);
        break;
    }
    /* A read-back that differs fails the upload and leaves RAMINIT off. */
    {
        Model bad = m;
        bad.flip_read = 0x01;
        const HapBus badBus = {m_read, m_write, m_sleep, &bad};
        Hap hb = h;
        CHECK(hap_load_ram(&badBus, &hb, lib, size) != 0 && hb.error == HAP_ERR_VERIFY && !raminit(&bad));
    }
    CHECK(hap_play(&bus, &h, 64) == 0 && m.playing && h.playing);
    switch (family) {
    case HAP_AW8697:
        CHECK(m.reg[0x07] == 11 && m.reg[0x08] == 0 && (m.reg[0x0f] >> 4) == 15 && (m.reg[0x04] & 0x0f) == 0 && m.reg[0x39] == 64);
        break;
    case HAP_AW86927:
        CHECK(m.reg[0x0a] == 11 && m.reg[0x0b] == 0 && (m.reg[0x12] >> 4) == 15 && (m.reg[0x08] & 3) == 0 && !(m.reg[0x06] & 0x80) && m.reg[0x07] == 64);
        break;
    case HAP_SIH688X:
        CHECK(m.reg[0x10] == 11 && m.reg[0x11] == 0 && (m.reg[0x18] >> 4) == 15 && (m.reg[0x06] & 1) && m.reg[0x07] == 64 && (m.reg[0x0f] & 1));
        break;
    }
    CHECK(hap_set_gain(&bus, &h, 200) == 0 && h.gain == HAP_GAIN_FULL);
    CHECK(hap_stop(&bus, &h) == 0 && !m.playing && !h.playing && h.standby_timeouts == 0);
    if (family == HAP_AW8697) CHECK(m.reg[0x04] & 1);
    if (family == HAP_SIH688X) CHECK(!(m.reg[0x04] & 2) && m.reg[0x0f] == 0x08);
    CHECK(m.wrong_address == 0);
    free(lib);
}

/* The AW86927's measurements, battery compensation and click. */
static void motor(uint16_t vbat_code, uint16_t period, uint16_t f0, uint8_t trim, uint8_t full) {
    Model m;
    model_reset(&m, HAP_AW86927);
    m.adc[0] = vbat_code; m.adc[3] = 135; m.period = period;
    const HapBus bus = {m_read, m_write, m_sleep, &m};
    Hap h;
    size_t size;
    uint8_t *lib = library(5000, &size);
    CHECK(hap_identify(&bus, &h) == 0 && hap_init(&bus, &h) == 0 && hap_load_ram(&bus, &h, lib, size) == 0);
    CHECK(hap_calibrate(&bus, &h) == 0 && m.cont_reads == 1);
    CHECK(h.f0 == f0 && h.cont_f0 == f0 && h.trim == trim && m.reg[0x79] == trim && m.reg[0x5b] == 0 && h.coil_mohm == 8009);
    CHECK(!(m.reg[0x18] & 0x20) && !(m.reg[0x08] & 4) && !(m.reg[0x4c] & 0x40) && !raminit(&m) && !m.playing);
    CHECK(hap_click(&bus, &h, HAP_GAIN_FULL) == 0 && m.playing && m.reg[0x0a] == 1 && !(m.reg[0x12] >> 4) && m.reg[0x06] == (0x80 | 95));
    CHECK(m.reg[0x07] == full && h.gain == HAP_GAIN_FULL && full <= 151);
    HapState s;
    CHECK(hap_state(&bus, &h, &s) == 0 && s.glb == 7 && hap_stop(&bus, &h) == 0);
    CHECK(hap_play(&bus, &h, HAP_GAIN_FULL) == 0 && m.reg[0x0a] == 11 && !(m.reg[0x06] & 0x80) && m.reg[0x07] == full);   /* unboosted again */
    CHECK(hap_stop(&bus, &h) == 0);
    free(lib);
}

int main(void) {
    motor(674, 2259, 1699, 0, 132);          /* 3998 mV, 169.9 Hz */
    motor(500, 2300, 1669, 0x38, 151);       /* below 3500 mV: the stock cap; -0.77 % is -8 steps of 0.24 % (stock rounding) */
    motor(758, 2200, 1745, 0x0b, 118);       /* 4497 mV; +11 steps */
    motor(900, 0, 0, 0, 118);                /* no back-EMF: untrimmed; battery limited to 4500 mV */
    motor(674, 3000, 1280, 0, 132);          /* outside 7 %: untrimmed */
    part(HAP_AW8697);
    part(HAP_AW86927);
    part(HAP_SIH688X);
    {
        Model m;
        model_reset(&m, HAP_NONE);
        const HapBus bus = {m_read, m_write, m_sleep, &m};
        Hap h;
        CHECK(hap_identify(&bus, &h) != 0 && h.error == HAP_ERR_ABSENT);
    }
    CHECK(hap_gain(0) == 0 && hap_gain(127) == HAP_GAIN_FULL && hap_gain(255) == HAP_GAIN_FULL && hap_gain(1) == 2 && hap_gain(64) == 65);
    {
        size_t size;
        uint8_t *big = library(HAP_RAM_MAX + 1, &size);
        CHECK(hap_ram_valid(big, size) != 0);
        free(big);
    }
    puts("haptics host: PASS");
    return 0;
}
