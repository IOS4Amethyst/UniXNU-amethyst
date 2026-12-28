// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host test of the button press length (package/touch/AmethystButtons.h): cc -Wall -Werror -o t check-buttons-hold.c && ./t
#include <assert.h>
#include <stdio.h>
#include "../package/touch/AmethystButtons.h"
static struct AmethystButtonsFilter f; static struct AmethystButtonsHold h;
static uint64_t t, at[64]; static uint8_t rep[64]; static int n;
static void run(uint8_t keys, unsigned ms, int ok) {
    for (unsigned i = 0; i < ms; i += 11, t += 11) {
        uint8_t r = 0;
        amethyst_buttons_step(&f, ok, keys, &r);
        if (amethyst_buttons_hold(&h, ok, r, t, &r)) {assert(n < 64); at[n] = t; rep[n++] = r;}
    }
}
static void reset(void) {f = (struct AmethystButtonsFilter){0}; h = (struct AmethystButtonsHold){0}; n = 0; t = 5000;}
int main(void) {
    for (unsigned len = 22; len <= 600; len += 11) {      // one press of any length: press, then release, never under the minimum
        reset(); run(0, 100, 1); run(8, len, 1); run(0, 500, 1);
        assert(n == 2 && rep[0] == 8 && rep[1] == 0 && at[1] - at[0] >= AMETHYST_BUTTONS_HOLD_MS);
        if (len > 150) assert(at[1] - at[0] <= len + 22 && !h.stretched);
        assert(h.last_ms + 22 >= len && h.last_ms <= len + 22);
    }
    for (unsigned gap = 22; gap <= 200; gap += 11) {      // a quick double press stays two presses
        reset(); run(8, 33, 1); run(0, gap, 1); run(8, 33, 1); run(0, 500, 1);
        assert(n == 4 && rep[0] == 8 && !rep[1] && rep[2] == 8 && !rep[3]);
    }
    reset(); run(12, 44, 1); run(8, 400, 1); run(0, 400, 1);   // power held while volume up is tapped
    assert(n == 3 && rep[0] == 12 && rep[1] == 8 && !rep[2]);
    reset(); run(8, 1000, 1); assert(n == 1); run(8, 22, 0); assert(n == 2 && !rep[1]);   // lost bus: released at once
    run(0, 200, 0); assert(n == 2); run(8, 200, 1); assert(n == 3 && rep[2] == 8);
    reset(); run(2, 11, 1); run(0, 300, 1); assert(n == 0);    // a single noisy sample is no press
    puts("button press length: PASS"); return 0;
}
