// SPDX-License-Identifier: BSD-2-Clause-Patent
// Register facts: camcc-volcano.c, gcc-volcano.c (vendor kernel) and camcc-milos.c, gcc-milos.c (Linux). Rates: volcano-camera.dtsi, level "svs".
#include "CameraClock.h"
enum {Enable = 1u << 0, Gated = 1u << 1, ClockOff = 1u << 31};                                   // branch
enum {Update = 1u << 0, RootOn = 1u << 1, RootOff = 1u << 31, RootCfg = 4, RootCfgMask = 0x10371f};     // root
enum {Collapse = 1u << 0, HwControl = 1u << 1, Override = 1u << 2, Retain = 1u << 11, Waits = 0xfffu << 12, PowerCfg = 4,
      PoweredUp = 1u << 16, PoweredDown = 1u << 15};                                              // power domain
enum {Mode = 0, Run = 4, L = 0x10, Alpha = 0x14, UserCtl = 0x18, UserCtlU = 0x1c, ConfigCtl = 0x20, ConfigCtlU = 0x24, ConfigCtlU1 = 0x28,
      TestCtl = 0x2c, TestCtlU = 0x30, TestCtlU1 = 0x34, TestCtlU2 = 0x38, Outputs = 7, OutputOn = 1u << 0, NoReset = 1u << 2, Locked = 1u << 31};
enum {Pll0 = 0x0000, Pll4 = 0x4000, Domain = 0x25004};
enum {GccAhb = 0x04, GccHfAxi = 0x10, GccSfAxi = 0x14, GccHfXo = 0x18, GccSfXo = 0x1c};

struct Root {uint32_t offset, source, half;};      // half: the divider times two
static const struct Root roots[] = {
    {0x1a04c, 6, 15},       // slow AHB 80 MHz: PLL0 even (600) / 7.5
    {0x1a030, 6, 8},        // fast AHB 150 MHz
    {0x2401c, 6, 5},        // camera NoC 240 MHz
    {0x1c05c, 6, 3},        // CPHY receiver 400 MHz
    {0x1c030, 6, 3},        // CSID 0, 400 MHz
    {0x1904c, 6, 4},        // CSI 2 timer 300 MHz, the test generator's
    {0x1c004, 2, 2},        // TFE 0, 570 MHz: PLL4 even
};
// Buses first. Off goes backwards.
static const uint32_t branches[] = {0x25038 /* power domain's */, 0x2505c /* sleep */, 0x25018 /* SoC AHB */, 0x23004 /* CPAS AHB */,
    0x2501c /* core AHB */, 0x20038 /* timer */, 0x2404c /* NoC, not real time */, 0x24034 /* NoC, real time */, 0x24010 /* HF */, 0x24004 /* SF */,
    0x1c078 /* TFE 0 AHB */, 0x1c048 /* CSID 0 */, 0x1c074 /* its CPHY receiver */, 0x1c01c /* TFE 0 */, 0x19068 /* CSIPHY 2 */, 0x19064 /* its timer */};
enum {Roots = sizeof roots / sizeof roots[0], Branches = sizeof branches / sizeof branches[0], AlwaysOn = 2, CoreAhb = 0x2501c};

typedef const struct CameraClockIo Io;
static uint32_t rd(Io *io, uint32_t o) {return io->read(io->context, CameraCc, o);}
static void wr(Io *io, uint32_t o, uint32_t v) {io->write(io->context, CameraCc, o, v);}
static void set(Io *io, uint32_t o, uint32_t mask, uint32_t v) {wr(io, o, (rd(io, o) & ~mask) | (v & mask));}
static void gcc(Io *io, uint32_t o, bool on) {io->write(io->context, CameraGcc, o, (io->read(io->context, CameraGcc, o) & ~1u) | on);}
static bool wait(Io *io, uint32_t o, uint32_t mask, uint32_t want, unsigned tries) {
    for (unsigned i = 0; i < tries; ++i) {
        if ((rd(io, o) & mask) == want) return true;
        io->delay_us(io->context, 1);
    }
    return (rd(io, o) & mask) == want;
}
static bool failed(Io *io, struct CameraClock *s, uint32_t step, uint32_t offset) {
    s->step = step; s->offset = offset; s->value = rd(io, offset);
    return false;
}
static bool pll_on(Io *io, uint32_t p, uint32_t l, uint32_t alpha, uint32_t user) {
    const uint32_t rows[][2] = {{L, l | 0x44u << 16 | 0x44u << 24}, {Alpha, alpha}, {ConfigCtl, 0x20485699}, {ConfigCtlU, 0x00182261},
        {ConfigCtlU1, 0x82aa299c}, {UserCtl, user}, {UserCtlU, 5}, {TestCtl, 0}, {TestCtlU, 3}, {TestCtlU1, 0x9000}, {TestCtlU2, 0x34}};
    for (unsigned i = 0; i < sizeof rows / sizeof rows[0]; ++i) wr(io, p + rows[i][0], rows[i][1]);
    set(io, p + Mode, OutputOn, 0);
    wr(io, p + Run, 0);
    set(io, p + Mode, NoReset, NoReset);
    wr(io, p + Run, 1);
    if (!wait(io, p + Mode, Locked, Locked, 1500)) return false;
    set(io, p + UserCtl, Outputs, Outputs);
    set(io, p + Mode, OutputOn, OutputOn);
    return true;
}
static void pll_off(Io *io, uint32_t p) {
    set(io, p + Mode, OutputOn, 0);
    io->delay_us(io->context, 1);
    set(io, p + UserCtl, Outputs, 0);
    wr(io, p + Run, 0);
}
static bool root(Io *io, uint32_t o, uint32_t cfg) {
    set(io, o, RootOn, RootOn);
    bool ok = wait(io, o, RootOff, 0, 500);
    if (ok) {
        set(io, o + RootCfg, RootCfgMask, cfg);
        set(io, o, Update, Update);
        ok = wait(io, o, Update, 0, 500);
    }
    set(io, o, RootOn, 0);
    return ok;
}
static bool branch_on(Io *io, uint32_t o) {
    set(io, o, Enable, Enable);
    if (o == CoreAhb) {io->delay_us(io->context, 10); return true;}      // Linux does not poll this one
    return (rd(io, o) & Gated) || wait(io, o, ClockOff, 0, 200);
}
static void unwind(Io *io) {
    for (unsigned i = Branches; i-- > AlwaysOn;) set(io, branches[i], Enable, 0);
    for (unsigned i = Roots; i--;) root(io, roots[i].offset, 0);         // the crystal, so that the PLLs may stop
    pll_off(io, Pll4);
    pll_off(io, Pll0);
    gcc(io, GccSfAxi, false);
    gcc(io, GccHfAxi, false);
    set(io, Domain, Collapse, Collapse);
    (void)wait(io, Domain + PowerCfg, PoweredDown, PoweredDown, 2000);
}
bool camera_clock_on(Io *io, struct CameraClock *s) {
    if (s->on) return true;
    s->step = CameraClockOk;
    gcc(io, GccAhb, true);                                               // without it every read below hangs the phone
    gcc(io, GccHfXo, true);
    gcc(io, GccSfXo, true);
    io->delay_us(io->context, 10);
    // Somebody else's: left alone.
    if (rd(io, Pll0 + Run) & 1) return failed(io, s, CameraClockBusy, Pll0 + Mode);
    if (rd(io, Pll4 + Run) & 1) return failed(io, s, CameraClockBusy, Pll4 + Mode);
    for (unsigned i = 0; i < AlwaysOn; ++i) set(io, branches[i], Enable, Enable);
    set(io, Domain, HwControl | Override | Waits, 2u << 20 | 2u << 16 | 0xfu << 12);
    set(io, Domain, Collapse, 0);
    if (!wait(io, Domain + PowerCfg, PoweredUp, PoweredUp, 2000)) {(void)failed(io, s, CameraClockPower, Domain + PowerCfg); goto off;}
    io->delay_us(io->context, 1);
    set(io, Domain, Retain, Retain);
    if (!pll_on(io, Pll0, 0x3e, 0x8000, 0x8400)) {(void)failed(io, s, CameraClockPll0, Pll0 + Mode); goto off;}       // 1200 MHz
    if (!pll_on(io, Pll4, 0x3b, 0x6000, 0x0400)) {(void)failed(io, s, CameraClockPll4, Pll4 + Mode); goto off;}       // 1140 MHz
    for (unsigned i = 0; i < Roots; ++i)
        if (!root(io, roots[i].offset, roots[i].source << 8 | (roots[i].half - 1))) {(void)failed(io, s, CameraClockRoot, roots[i].offset); goto off;}
    gcc(io, GccHfAxi, true);
    gcc(io, GccSfAxi, true);
    for (unsigned i = AlwaysOn; i < Branches; ++i)
        if (!branch_on(io, branches[i])) {(void)failed(io, s, CameraClockBranch, branches[i]); goto off;}
    return s->on = true;
off:
    unwind(io);
    return false;
}
void camera_clock_off(Io *io, struct CameraClock *s) {
    if (!s->on) return;
    unwind(io);
    s->on = false;
}
