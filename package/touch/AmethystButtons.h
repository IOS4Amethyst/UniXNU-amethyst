// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>
// Consumer report bits: power, volume increment, volume decrement. Bit0
// (Home in the legacy combined descriptor) is deliberately never generated.
static inline uint8_t amethyst_buttons_mask(uint8_t pon,uint8_t gpio) {
    return ((pon&0x80)?2:0)|((gpio&1)?0:4)|((pon&0x40)?8:0);
}
// ponytail: two samples at 10ms intervals; use interrupts if short taps require it.
struct AmethystButtonsFilter { uint8_t previous,stable; };
static inline int amethyst_buttons_step(struct AmethystButtonsFilter *f,
    int transport_ok,uint8_t sample,uint8_t *report) {
    if(!f || !report)return 0;
    if(!transport_ok) {
        // Release held keys on transport loss, never synthesize a press.
        f->previous=0;*report=0;
        int changed=f->stable!=0;f->stable=0;return changed;
    }
    sample&=14;
    int changed=sample==f->previous && sample!=f->stable;
    if(changed)f->stable=sample;
    f->previous=sample;*report=f->stable;return changed;
}
// iOS drops power presses under 150 ms from a keyboard (AmethystButtonsHid.cpp amethyst_hid_no_lock_delay turns that off). In case the
// setting comes too late, a press lasts at least this long for iOS: the release waits. A key pressed again while its release waits is released at once and
// pressed on the next step, so a double press stays two presses.
#define AMETHYST_BUTTONS_HOLD_MS 180u
struct AmethystButtonsHold { uint8_t in,out,owed; uint64_t since[4]; uint32_t last_ms,least_ms,stretched; };
// in: the filter's keys, ok: the last read worked (when not, keys go up at once). Returns 1 when *report changed.
static inline int amethyst_buttons_hold(struct AmethystButtonsHold *h,int ok,uint8_t in,uint64_t now,uint8_t *report) {
    uint8_t out=h->out;
    for(unsigned b=1;b<4;++b) {
        const uint8_t bit=(uint8_t)(1u<<b);
        const uint64_t held=now-h->since[b];
        if(!ok) {out&=(uint8_t)~bit;h->owed&=(uint8_t)~bit;continue;}
        if((h->in&bit) && !(in&bit)) {          // the real release: its press length
            h->last_ms=held>0xffffffffu?0xffffffffu:(uint32_t)held;
            if(!h->least_ms || h->last_ms<h->least_ms)h->least_ms=h->last_ms;
            if(held<AMETHYST_BUTTONS_HOLD_MS)h->stretched=h->stretched+1;
            h->owed|=bit;
        }
        if(h->owed&bit) {
            if((in&bit) || held>=AMETHYST_BUTTONS_HOLD_MS) {out&=(uint8_t)~bit;h->owed&=(uint8_t)~bit;}
        } else if((in&bit) && !(out&bit)) {out|=bit;h->since[b]=now;}
    }
    h->in=ok?in:0;
    const int changed=out!=h->out;
    h->out=out;*report=out;return changed;
}
