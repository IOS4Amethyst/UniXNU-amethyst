/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host test for SoftI2c.c: a chip on a modelled open-drain bus (start, address, register pointer, auto-increment, repeated start, ACK and
 * NACK, clock stretching, a line left held). Built and run by scripts/check-amethyst-haptics-host.py. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "SoftI2c.h"

#define CHECK(c) do {if (!(c)) {fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); exit(1);}} while (0)

typedef struct {
    int m_scl, m_sda, s_sda, s_scl_hold;   /* 1: pulled low by the master / the chip */
    int stretch;                           /* half periods the chip holds SCL at each byte */
    int foreign;                           /* another master pulls SDA */
    int active, bits, phase, reading, ack_next, starts, stops, writes;   /* phase 0 address, 1 register, 2 data */
    uint8_t shift, ptr, reg[256];
} Bus;
enum {ADDRESS = 0x5a};

static int scl(Bus *b) {return !(b->m_scl || b->s_scl_hold);}
static int sda(Bus *b) {return !(b->m_sda || b->s_sda || b->foreign);}
static void rising(Bus *b) {
    if (!b->active) return;
    if (b->bits < 8) {if (!b->reading) b->shift = (uint8_t)(b->shift << 1 | sda(b)); b->bits++;}
    else {if (b->reading && sda(b)) b->active = 0; b->bits = 9;}   /* the master's NACK ends a read */
}
static void falling(Bus *b) {
    b->s_sda = 0;
    if (!b->active) return;
    if (b->bits == 8 && !b->reading) {
        int ack = 1;
        if (b->phase == 0) {ack = b->shift >> 1 == ADDRESS; if (!ack) b->active = 0;}
        else if (b->phase == 1) b->ptr = b->shift;
        else {b->reg[b->ptr++] = b->shift; b->writes++;}
        b->s_sda = ack;
        b->s_scl_hold = b->stretch;
    } else if (b->bits == 9 || (b->bits == 0 && b->reading)) {
        if (b->bits == 9) {
            if (b->phase == 0) {b->reading = b->shift & 1; b->phase = b->reading ? 2 : 1;} else if (b->phase == 1) b->phase = 2;
            b->bits = 0;
            if (b->reading) b->shift = b->reg[b->ptr++];
        }
        if (b->reading) b->s_sda = !(b->shift >> 7 & 1);
    } else if (b->reading && b->bits < 8) b->s_sda = !(b->shift >> (7 - b->bits) & 1);
}
static void drive(Bus *b, int *line, int low) {
    const int c = scl(b), d = sda(b);
    *line = low;
    const int c2 = scl(b), d2 = sda(b);
    if (c && c2 && d && !d2) {b->active = 1; b->bits = b->phase = b->reading = 0; b->starts++;}
    else if (c && c2 && !d && d2) {b->active = 0; b->stops++;}
    else if (!c && c2) rising(b);
    else if (c && !c2) falling(b);
}
static void setScl(void *c, int low) {Bus *b = c; drive(b, &b->m_scl, low);}
static void setSda(void *c, int low) {Bus *b = c; drive(b, &b->m_sda, low);}
static int getScl(void *c) {return scl(c);}
static int getSda(void *c) {return sda(c);}
static void half(void *c) {Bus *b = c; if (b->s_scl_hold && !b->m_scl) {if (--b->s_scl_hold == 0) rising(b);}}

int main(void) {
    for (int stretch = 0; stretch < 6; stretch += 5) {
        Bus m;
        memset(&m, 0, sizeof m);
        m.stretch = stretch;
        const SoftI2c b = {setScl, setSda, getScl, getSda, half, &m};
        uint32_t rx = 0;
        CHECK(soft_i2c_prepare(&b) == 0);
        const uint8_t w[] = {0x10, 0xde, 0xad, 0xbe, 0xef, 0x00, 0xff, 0x55};
        CHECK(soft_i2c_transfer(&b, ADDRESS, w, sizeof w, 0, &rx) == 0);
        CHECK(m.writes == 7 && !memcmp(m.reg + 0x10, w + 1, 7) && m.starts == 1 && m.stops == 1 && !m.active);
        const uint8_t at = 0x10;
        CHECK(soft_i2c_transfer(&b, ADDRESS, &at, 1, 1, &rx) == 0 && rx == 0xde);
        CHECK(soft_i2c_transfer(&b, ADDRESS, &at, 1, 4, &rx) == 0 && rx == 0xefbeadde);
        CHECK(m.starts == 5 && scl(&m) && sda(&m));
        for (unsigned v = 0; v < 256; ++v) {
            const uint8_t one[2] = {0x80, (uint8_t)v};
            CHECK(soft_i2c_transfer(&b, ADDRESS, one, 2, 0, &rx) == 0 && soft_i2c_transfer(&b, ADDRESS, one, 1, 1, &rx) == 0 && rx == v);
        }
        rx = 0x1234;
        CHECK(soft_i2c_transfer(&b, 0x6b, &at, 1, 1, &rx) == SoftI2cNack && rx == 0x1234 && scl(&m) && sda(&m));
        CHECK(soft_i2c_transfer(&b, ADDRESS, &at, 1, 1, &rx) == 0 && rx == 0xde);   /* and the bus still works */
    }
    Bus m;
    memset(&m, 0, sizeof m);
    const SoftI2c b = {setScl, setSda, getScl, getSda, half, &m};
    uint32_t rx = 0;
    const uint8_t at = 0;
    m.foreign = 1;
    CHECK(soft_i2c_prepare(&b) != 0 && soft_i2c_transfer(&b, ADDRESS, &at, 1, 1, &rx) == SoftI2cStuck);
    m.foreign = 0;
    m.s_scl_hold = 1 << 20;
    CHECK(soft_i2c_prepare(&b) == SoftI2cStuck && soft_i2c_transfer(&b, ADDRESS, &at, 1, 1, &rx) == SoftI2cStuck);
    /* A read broken off while the chip sends a 0: it holds SDA until it is clocked out. */
    memset(&m, 0, sizeof m);
    m.active = 1; m.reading = 1; m.phase = 2; m.bits = 3; m.s_sda = 1; m.shift = 0;
    CHECK(!sda(&m) && soft_i2c_prepare(&b) == 0 && sda(&m) && scl(&m));
    m.reg[0] = 0x92;
    CHECK(soft_i2c_transfer(&b, ADDRESS, &at, 1, 1, &rx) == 0 && rx == 0x92);
    puts("soft I2C: ok");
    return 0;
}
