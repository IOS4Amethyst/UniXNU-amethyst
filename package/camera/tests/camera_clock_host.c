// SPDX-License-Identifier: BSD-2-Clause-Patent
// The camera clocks against a small model of the controllers: every register that can fail must leave the block off.
#include "../CameraClock.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
static uint32_t cc[CAMERA_CC_SIZE / 4], g[8], dead;      // dead: the register that never answers
static unsigned waited;
static const uint32_t rootAt[] = {0x1a04c, 0x1a030, 0x2401c, 0x1c05c, 0x1c030, 0x1904c, 0x1c004};
static const uint32_t branchAt[] = {0x25018, 0x23004, 0x2501c, 0x20038, 0x2404c, 0x24034, 0x24010, 0x24004, 0x1c078, 0x1c048, 0x1c074, 0x1c01c, 0x19068, 0x19064};
static int isRoot(uint32_t o) {for (unsigned i = 0; i < 7; ++i) if (rootAt[i] == o) return 1; return 0;}
static int isBranch(uint32_t o) {for (unsigned i = 0; i < 14; ++i) if (branchAt[i] == o) return 1; return 0;}
static int powered(void) {return !(cc[0x25004 / 4] & 1);}
static uint32_t rd(void *c, enum CameraWindow w, uint32_t o) {
    (void)c;
    if (w == CameraGcc) {assert(o < sizeof g); return g[o / 4];}
    assert(o < sizeof cc && !(o & 3) && (g[1] & 1));     // the bus clock is off: the phone would hang here
    const uint32_t v = cc[o / 4];
    if (o == 0 || o == 0x4000) return v | ((cc[o / 4 + 1] & 1) && dead != o ? 1u << 31 : 0);
    if (o == 0x25008) return powered() ? (dead == o ? 0 : 1u << 16) : 1u << 15;
    if (isRoot(o)) return v | (dead == o || !(v & 2) ? 1u << 31 : 0);
    if (isBranch(o)) return v | (!(v & 1) || dead == o ? 1u << 31 : 0);
    return v;
}
static void wr(void *c, enum CameraWindow w, uint32_t o, uint32_t v) {
    (void)c;
    if (w == CameraGcc) {assert(o < sizeof g); g[o / 4] = v; return;}
    assert(o < sizeof cc && !(o & 3) && (g[1] & 1));
    const int pll = (o & ~0x4000u) < 0x3c, root = isRoot(o) || isRoot(o - 4);
    assert(pll || root || isBranch(o) || o == 0x25004 || o == 0x25038 || o == 0x2505c);
    if (isBranch(o) && (v & 1)) {
        assert(powered() && (cc[0] & 1));                // no branch before its power and source
        if (o == 0x1c01c) assert((cc[0x1c008 / 4] & 0x71f) == 0x201 && (cc[0x1000] & 1));
    }
    if (pll || isRoot(o) || isBranch(o)) v &= ~(1u << 31);
    if (isRoot(o)) v &= ~1u;
    cc[o / 4] = v;
}
static void delay(void *c, unsigned us) {(void)c; waited += us;}
static const struct CameraClockIo io = {0, rd, wr, delay};
static void reset(void) {memset(cc, 0, sizeof cc); memset(g, 0, sizeof g); cc[0x25004 / 4] = 1; dead = ~0u; waited = 0;}
static void off(void) {
    assert(!powered() && !(cc[0] & 1) && !(cc[1] & 1) && !(cc[0x1000] & 1) && !(cc[0x1001] & 1) && !(g[4] & 1) && !(g[5] & 1));
    for (unsigned i = 0; i < 14; ++i) assert(!(cc[branchAt[i] / 4] & 1));
    for (unsigned i = 0; i < 7; ++i) if (dead != rootAt[i]) assert(!(cc[rootAt[i] / 4 + 1] & 0x71f));
}
int main(void) {
    struct CameraClock s = {0};
    reset();
    for (unsigned round = 0; round < 3; ++round) {
        assert(camera_clock_on(&io, &s) && s.on && camera_clock_on(&io, &s));
        assert((cc[4] & 0xffff) == 62 && cc[5] == 0x8000 && (cc[0x1004] & 0xffff) == 59 && cc[0x1005] == 0x6000);      // 62.5 and 59.375 x 19.2 MHz
        assert((cc[0x1a050 / 4] & 0x71f) == 0x60e && (cc[0x1a034 / 4] & 0x71f) == 0x607 && (cc[0x24020 / 4] & 0x71f) == 0x604);
        assert((cc[0x1c060 / 4] & 0x71f) == 0x602 && (cc[0x1c034 / 4] & 0x71f) == 0x602 && (cc[0x19050 / 4] & 0x71f) == 0x603);
        camera_clock_off(&io, &s);
        assert(!s.on);
        off();
        camera_clock_off(&io, &s);
    }
    static const struct {uint32_t offset, step;} faults[] = {{0x25008, CameraClockPower}, {0, CameraClockPll0}, {0x4000, CameraClockPll4}};
    for (unsigned i = 0; i < 3 + 7 + 14; ++i) {
        const uint32_t at = i < 3 ? faults[i].offset : i < 10 ? rootAt[i - 3] : branchAt[i - 10];
        const uint32_t step = i < 3 ? faults[i].step : i < 10 ? CameraClockRoot : CameraClockBranch;
        if (at == 0x2501c) continue;                     // not polled
        reset(); dead = at; s = (struct CameraClock){0};
        assert(!camera_clock_on(&io, &s) && !s.on && s.step == step && s.offset == at);
        off();
        assert(waited < 20000);
    }
    reset(); cc[1] = 1; s = (struct CameraClock){0};
    assert(!camera_clock_on(&io, &s) && s.step == CameraClockBusy && cc[1] == 1 && !powered());
    puts("camera clocks: on, off, every failure leaves all of it off, a running PLL is left alone: ok");
    return 0;
}
