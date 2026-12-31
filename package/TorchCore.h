// SPDX-License-Identifier: BSD-2-Clause-Patent
// The camera LED as a torch: four-channel flash block of the PMXR2230 (SPMI SID 1, 0xee00). No kernel calls, scripts/test-amethyst-torch.py runs
// it on the PC. Register facts from UniXNU/QcomPmicFlash FuxiFlashCore.h. Torch only: the strobe's large currents are not offered.
#ifndef AMETHYST_TORCH_CORE_H
#define AMETHYST_TORCH_CORE_H
#include <stdint.h>
enum {
    TORCH_PPID = 0x1ee, TORCH_TYPE = 0x04, TORCH_SUBTYPE = 0x05, TORCH_STATUS1 = 0x06, TORCH_STATUS2 = 0x07,
    TORCH_TIMER = 0x3e, TORCH_TARGET = 0x42, TORCH_MODULE = 0x46, TORCH_STEP = 0x49, TORCH_STROBE = 0x4a, TORCH_CHANNELS = 0x4e,
    TORCH_LEDS = 4,                     // amethyst-sm7635-camera-sensor.dtsi names torch0 alone (430 mA); lit, nothing was seen on 2027-01-01
    TORCH_MAX_MA = 100, TORCH_STEP_MA = 5, TORCH_TIMER_MS = 1280,
};
struct TorchBus {void *context; int (*read)(void *, uint8_t, uint8_t *); int (*write)(void *, uint8_t, uint8_t);};
static inline int torch_mask(const struct TorchBus *b, uint8_t reg, uint8_t mask, uint8_t value) {
    uint8_t now = 0;
    const int e = b->read(b->context, reg, &now);
    return e ? e : b->write(b->context, reg, (uint8_t)((now & ~mask) | (value & mask)));
}
// Every step runs even if an earlier one failed: the light must go out. Returns the first error.
static inline int torch_off(const struct TorchBus *b, uint8_t led) {
    const int channel = b->write(b->context, TORCH_CHANNELS, 0), module = b->write(b->context, TORCH_MODULE, 0);
    const int target = b->write(b->context, TORCH_TARGET + led, 0);
    return channel ? channel : module ? module : target;
}
// 0: the block is the one this file knows. Reads only.
static inline int torch_find(const struct TorchBus *b) {
    uint8_t type = 0, subtype = 0;
    int e = b->read(b->context, TORCH_TYPE, &type);
    if (!e) e = b->read(b->context, TORCH_SUBTYPE, &subtype);
    return e ? e : type == 0x18 && subtype == 7 ? 0 : -19;
}
// timed: the chip itself ends it after TORCH_TIMER_MS. Any error, or a fault the chip reports, leaves it off.
static inline int torch_on(const struct TorchBus *b, uint8_t led, uint32_t ma, int timed) {
    if (led >= TORCH_LEDS) return -22;
    if (ma < TORCH_STEP_MA) return torch_off(b, led);
    if (ma > TORCH_MAX_MA) ma = TORCH_MAX_MA;
    const uint8_t bit = (uint8_t)(1u << led);
    uint8_t status = 0;
    int e = torch_find(b);
    if (e) return e;
    e = b->write(b->context, TORCH_CHANNELS, 0);
    if (!e) e = b->read(b->context, TORCH_STATUS2, &status);
    if (!e && (status & 0x41)) e = -5;                                                       // supply too low, or too hot
    if (!e) e = torch_mask(b, TORCH_STEP, bit, bit);                                         // steps of 5 mA
    if (!e) e = b->write(b->context, TORCH_TIMER + led, timed ? 0xff : 0);
    if (!e) e = torch_mask(b, TORCH_STROBE + led, 0x74, 0);                        // started by register, not by a camera pin
    if (!e) e = torch_mask(b, TORCH_TARGET + led, 0x7f, (uint8_t)(ma / TORCH_STEP_MA - 1));
    if (!e) e = b->write(b->context, TORCH_MODULE, 0x80);
    if (!e) e = b->write(b->context, TORCH_CHANNELS, bit);
    if (e) torch_off(b, led);
    return e;
}
#endif
