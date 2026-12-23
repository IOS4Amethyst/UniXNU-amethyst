/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "SoftI2c.h"

/* Releases SCL and waits for it to rise: a slow chip may hold it low (clock stretching), for at most 200 half periods (1 ms). */
static int rise(const SoftI2c *b)
{
    b->scl(b->ctx, 0);
    for (unsigned i = 0; i < 200; ++i) {
        b->half(b->ctx);
        if (b->scl_level(b->ctx)) return SoftI2cOk;
    }
    return SoftI2cStuck;
}

static int start(const SoftI2c *b)
{
    b->sda(b->ctx, 0);
    b->half(b->ctx);
    const int e = rise(b);
    if (e) return e;
    if (!b->sda_level(b->ctx)) return SoftI2cStuck;
    b->sda(b->ctx, 1);
    b->half(b->ctx);
    b->scl(b->ctx, 1);
    b->half(b->ctx);
    return SoftI2cOk;
}

static int stop(const SoftI2c *b)
{
    b->sda(b->ctx, 1);
    b->half(b->ctx);
    const int e = rise(b);
    b->sda(b->ctx, 0);
    b->half(b->ctx);
    return e ? e : b->sda_level(b->ctx) ? SoftI2cOk : SoftI2cStuck;
}

/* One clock with SDA low or released; the line's level while SCL is high goes to *seen. */
static int clock_bit(const SoftI2c *b, int low, int *seen)
{
    b->sda(b->ctx, low);
    b->half(b->ctx);
    const int e = rise(b);
    if (e) return e;
    *seen = b->sda_level(b->ctx) != 0;
    b->half(b->ctx);
    b->scl(b->ctx, 1);
    return SoftI2cOk;
}

static int write_byte(const SoftI2c *b, uint8_t value)
{
    int seen = 0;
    for (int bit = 7; bit >= 0; --bit) {
        const int one = value >> bit & 1, e = clock_bit(b, !one, &seen);
        if (e) return e;
        if (one && !seen) return SoftI2cLost;   /* another master drives the bus */
    }
    const int e = clock_bit(b, 0, &seen);
    return e ? e : seen ? SoftI2cNack : SoftI2cOk;
}

static int read_byte(const SoftI2c *b, int last, uint8_t *value)
{
    int seen = 0;
    uint8_t v = 0;
    for (int bit = 7; bit >= 0; --bit) {
        const int e = clock_bit(b, 0, &seen);
        if (e) return e;
        v = (uint8_t)(v << 1 | seen);
    }
    *value = v;
    return clock_bit(b, !last, &seen);
}

int soft_i2c_prepare(const SoftI2c *b)
{
    b->sda(b->ctx, 0);
    int e = rise(b), seen = 0;
    if (e) return e;
    if (b->sda_level(b->ctx)) return SoftI2cOk;
    b->scl(b->ctx, 1);
    for (unsigned i = 0; i < 9 && !seen; ++i)
        if ((e = clock_bit(b, 0, &seen))) return e;
    return stop(b);
}

int soft_i2c_transfer(const SoftI2c *b, uint8_t address, const uint8_t *bytes, uint32_t length, uint32_t read_length, uint32_t *rx)
{
    if (!length || read_length > 4) return SoftI2cStuck;
    int e = start(b);
    if (e) return e;
    e = write_byte(b, (uint8_t)(address << 1));
    for (uint32_t i = 0; !e && i < length; ++i) e = write_byte(b, bytes[i]);
    if (!e && read_length) {
        uint32_t v = 0;
        e = start(b);
        if (!e) e = write_byte(b, (uint8_t)(address << 1 | 1));
        for (uint32_t i = 0; !e && i < read_length; ++i) {
            uint8_t one = 0;
            e = read_byte(b, i + 1 == read_length, &one);
            v |= (uint32_t)one << (8 * i);
        }
        if (!e) *rx = v;
    }
    if (e == SoftI2cLost) {b->sda(b->ctx, 0); b->scl(b->ctx, 0); return e;}   /* leave the other master's transfer alone */
    const int s = stop(b);
    return e ? e : s;
}
