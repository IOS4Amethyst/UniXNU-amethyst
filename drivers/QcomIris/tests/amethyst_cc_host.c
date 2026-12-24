/* SPDX-License-Identifier: GPL-2.0-only */
/* sources: amethyst/AmethystVideoCc.c */
/* SM7635's video clocks against a small model of the controller; every step's hardware failure must leave everything off. */
#include "../amethyst/AmethystVideoCc.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
static uint32_t cc[0x10000 / 4], gcc[0x100];
static unsigned broken, bad;   /* which part does not answer; accesses outside the video registers */
enum {None, C0Gdsc, Lock, RootOff, Update, CtrlClk, Mvs0Gdsc};
static uint32_t rd(void *c, enum amethyst_video_cc_window w, uint32_t o)
{
    (void)c;
    if (w == AmethystVideoGcc) {if (o < 0x32000 || o >= 0x32400) {++bad; return 0;} return gcc[(o - 0x32000) / 4];}
    if (!(gcc[1] & 1)) ++bad;   /* the bus clock is off: on the phone this read hangs */
    assert(o < sizeof cc && !(o & 3));
    if (o == 0) return cc[0] | ((cc[1] & 1) && broken != Lock ? 1u << 31 : 0);
    if (o == 0x8000) return cc[o / 4] | (broken == RootOff || !(cc[o / 4] & 2) ? 1u << 31 : 0);
    if (o == 0x8050 || o == 0x80a8) {
        const bool on = !(cc[(o - 4) / 4] & 1), dead = broken == (o == 0x8050 ? C0Gdsc : Mvs0Gdsc);
        return on ? (dead ? 0 : 1u << 16) : 1u << 15;
    }
    if (o == 0x8064) return cc[o / 4] | (!(cc[o / 4] & 1) || broken == CtrlClk ? 1u << 31 : 0);
    return cc[o / 4];
}
static void wr(void *c, enum amethyst_video_cc_window w, uint32_t o, uint32_t v)
{
    (void)c;
    if (w == AmethystVideoGcc) {if (o != 0x32004 && o != 0x32018 && o != 0x32024) ++bad; else gcc[(o - 0x32000) / 4] = v; return;}
    if (!(gcc[1] & 1)) ++bad;
    static const uint32_t allowed[] = {0x8000, 0x8004, 0x804c, 0x8064, 0x80a4, 0x80b8, 0x80f4, 0x8124, 0x8140};
    bool ok = o < 0x3c;
    for (unsigned i = 0; i < sizeof allowed / 4; ++i) ok |= o == allowed[i];
    if (!ok) ++bad;
    if (o == 0 || o == 0x8000 || o == 0x8064) v &= ~(1u << 31);   /* status bits do not hold a written value */
    if (o == 0x8000 && broken != Update) v &= ~1u;
    cc[o / 4] = v;
}
static void delay(void *c, unsigned us) {(void)c; (void)us;}
static const struct amethyst_video_cc_io io = {NULL, rd, wr, delay};
static void reset(unsigned b) {memset(cc, 0, sizeof cc); memset(gcc, 0, sizeof gcc); cc[0x804c / 4] = cc[0x80a4 / 4] = 1; cc[0x80c4 / 4] = 2; cc[0x8070 / 4] = 1; broken = b; bad = 0;}
static void off(void)
{
    assert((cc[0x804c / 4] & 1) && (cc[0x80a4 / 4] & 1) && !(cc[0x8064 / 4] & 1) && !(cc[0x80b8 / 4] & 1) && !(gcc[6] & 1));
    assert(!(cc[1] & 1) && !(cc[0] & 1) && !(cc[0x8004 / 4] & 0x700));   /* PLL stopped, the root on XO */
}
int main(void)
{
    struct amethyst_video_cc_state s = {0};
    reset(None);
    assert(!amethyst_video_cc_configure(&io, &s, 1656000000u) && !amethyst_video_cc_configure(&io, &s, 0));   /* not a stock rate */
    assert(amethyst_video_cc_configure(&io, &s, 720000000u) && s.mvs0_div == 3 && s.mvs0c_div == 2);
    assert((cc[4] & 0xffff) == 37 && cc[5] == 0x8000);                    /* 37.5 x 19.2 MHz */
    for (unsigned round = 0; round < 3; ++round) {
        assert(amethyst_video_cc_controller_on(&io, &s) && amethyst_video_cc_hardware_on(&io, &s));
        assert((cc[0x8004 / 4] & 0x71f) == (1u << 8 | 1) && (cc[0x80b8 / 4] & 1) && (gcc[6] & 5) == 1 && !(cc[0x8064 / 4] & 4));
        assert(amethyst_video_cc_hardware_mode(&io, &s, true) && (cc[0x80a4 / 4] & 2));
        amethyst_video_cc_controller_off(&io, &s);
        assert(s.controller_on);                                         /* refused while the hardware is on */
        amethyst_video_cc_hardware_off(&io, &s);
        amethyst_video_cc_controller_off(&io, &s);
        off();
    }
    static const struct {unsigned broken, step;} faults[] = {{C0Gdsc, AmethystVideoStepMvs0cGdsc}, {Lock, AmethystVideoStepPll0Lock},
        {RootOff, AmethystVideoStepRcg}, {Update, AmethystVideoStepRcg}, {CtrlClk, AmethystVideoStepCtrlClock}, {Mvs0Gdsc, AmethystVideoStepMvs0Gdsc}};
    for (unsigned i = 0; i < sizeof faults / sizeof faults[0]; ++i) {
        reset(faults[i].broken); s = (struct amethyst_video_cc_state){0};
        assert(amethyst_video_cc_configure(&io, &s, 720000000u));
        if (faults[i].broken == Mvs0Gdsc) {
            assert(amethyst_video_cc_controller_on(&io, &s) && !amethyst_video_cc_hardware_on(&io, &s) && !s.hardware_on);
            amethyst_video_cc_controller_off(&io, &s);
        } else assert(!amethyst_video_cc_controller_on(&io, &s) && !s.controller_on);
        assert(s.failed_step == faults[i].step && !bad);
        off();
    }
    /* the boot loader's PLL is not touched */
    reset(None); cc[0] = 5; cc[1] = 1; s = (struct amethyst_video_cc_state){0};
    assert(!amethyst_video_cc_configure(&io, &s, 720000000u) && s.failed_step == AmethystVideoStepPll0Busy && cc[0] == 5 && cc[1] == 1 && !bad);
    puts("amethyst clocks: on, off, each failure unwound, only the video registers written: ok");
    return 0;
}
