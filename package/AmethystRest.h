// SPDX-License-Identifier: BSD-2-Clause-Patent
// One slow beat for the kernel loops that poll (buttons, touch, CPU and GPU speed, temperature, boot log) while the screen is off.
// Each of them woke a core on its own timer: about 240 times a second with the screen off (kaud146), and every wake costs a core
// power-up and two or more signals between cores. Resting, all their deadlines fall on multiples of one 25 ms beat, so one wake
// serves them all. /chosen amethyst-loop-rest=1 turns it on.
#ifndef AMETHYST_REST_H
#define AMETHYST_REST_H
#include <stdint.h>
enum {
    AMETHYST_BEAT_MS = 25,
    // In beats. The shortest real button press seen lasted 33 ms: one beat still sees it, and the button loop then goes on at 10 ms.
    AMETHYST_REST_BUTTONS = 1, AMETHYST_REST_CPU = 4, AMETHYST_REST_TOUCH = 5, AMETHYST_REST_GPU = 10,
    AMETHYST_REST_THERMAL = 20,   // 500 ms: under AMT_STALE_MS, after which the limits count as blind
    AMETHYST_REST_LOG = 400,      // 10 s
};
// The next multiple of beats * beat after now.
static inline uint64_t amethyst_rest_deadline(uint64_t now, uint64_t beat, unsigned beats)
{
    const uint64_t step = beat * (beats ? beats : 1);
    return step ? now - now % step + step : now;
}
#ifdef __cplusplus
extern "C" {
#endif
// Sleeps awake_ms; with the screen off and the switch on, until the next such beat or amethyst_rest_wake (CpuFreqProbe.cpp).
void amethyst_rest_sleep(unsigned awake_ms, unsigned beats) __attribute__((weak_import));
// Ends every such wait at once: the panel wakes, a button changed, the GPU got work.
void amethyst_rest_wake(void) __attribute__((weak_import));
#ifdef __cplusplus
}
#endif
#endif
