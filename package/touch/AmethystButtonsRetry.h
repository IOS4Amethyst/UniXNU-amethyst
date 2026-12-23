// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
/* The wait before the next button read: 10 ms while reads work, then 20, 40, ... up to 1 s as they keep failing. */
static inline unsigned amethyst_buttons_wait_ms(unsigned failed) {
    return failed>6?1000u:10u<<failed;
}
