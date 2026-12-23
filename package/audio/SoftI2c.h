/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* I2C in software on two open-drain pins, for a bus whose serial engine has its FIFO interface disabled (GENI_IF_DISABLE bit 0: the
 * engine then takes commands only through the GPI DMA controller). amethyst's SE7, the haptics chip's bus, is one: the device tree marks it
 * qcom,shared and stock Linux logs geni_i2c_gsi_xfer on it, while the amplifiers' SE12 logs "i2c fifo/se-dma mode". Same method as
 * Linux i2c-gpio. The caller blocks for the whole transfer (about 90 us a byte at the 5 us half period). */
#ifndef SOFT_I2C_H
#define SOFT_I2C_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

/* drive: low != 0 pulls the line to ground, 0 releases it to the pull-up. level: what the line reads. half: waits half a clock period. */
typedef struct {
    void (*scl)(void *ctx, int low);
    void (*sda)(void *ctx, int low);
    int (*scl_level)(void *ctx);
    int (*sda_level)(void *ctx);
    void (*half)(void *ctx);
    void *ctx;
} SoftI2c;

enum {SoftI2cOk = 0, SoftI2cNack = -1, SoftI2cStuck = -2, SoftI2cLost = -3};

/* Releases both lines and, when a chip still holds SDA from a broken transfer, clocks it out (at most 9 clocks). */
int soft_i2c_prepare(const SoftI2c *bus);
/* Writes length bytes, then, with read_length, a repeated start and read_length (1-4) bytes into rx, the first in bits 7:0. */
int soft_i2c_transfer(const SoftI2c *bus, uint8_t address, const uint8_t *bytes, uint32_t length, uint32_t read_length, uint32_t *rx);

#ifdef __cplusplus
}
#endif
#endif
