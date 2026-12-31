// SPDX-License-Identifier: BSD-2-Clause-Patent
// The raw path against a model: a picture arrives only if generator, receiver and writer were set up to match, and nothing runs afterwards.
#include "../CameraRaw.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
static uint32_t m[CAMERA_SIZE / 4];
static unsigned bad;            // 1 CSID reset, 2 TFE reset, 3 no picture, 4 CRC error, 5 writer error
static unsigned frames;
#define T(o) m[(CameraTfe0 + (o)) / 4]
#define G(o) m[(CameraTpg0 + (o)) / 4]
static void frame(void) {
    const uint32_t w = G(0x7c) >> 16, h = G(0x7c) & 0xffff, cfg = T(0x300);
    assert(T(0x3900) == 1 && T(0x1e60) == 1 && T(0x308) == 1 && (m[(CameraCpas + 0x1c) / 4] & 1));
    assert((cfg >> 31) && ((cfg >> 16) & 0x3f) == G(0x80) && ((cfg >> 12) & 15) == 15 && (T(0x100) >> 20 & 7) == 3);
    assert((T(0x100) & 3) == (G(0x64) >> 4 & 3));                                      // as many lanes on both sides
    assert(T(0x390c) == (h << 16 | w / 16) && T(0x3914) == w && T(0x3908) == w * h && T(0x393c) == 1 && T(0x3934) == 1 && !(T(0x3904) & 15));
    ++frames;
    T(0x3968) = T(0x3904);
    if (bad == 3) return;
    T(0x3028) |= 1u << 13;
    if (bad == 4) T(0x20) |= 1u << 19;
    if (bad == 5) T(0x3028) |= 1u << 31;
}
static uint32_t rd(void *c, uint32_t o) {(void)c; assert(o < CAMERA_SIZE && !(o & 3)); return m[o / 4];}
static void wr(void *c, uint32_t o, uint32_t v) {
    (void)c; assert(o < CAMERA_SIZE && !(o & 3));
    m[o / 4] = v;
    if (o == CameraTfe0 + 0x10 && bad != 1) T(0x70) |= 1;
    if (o == CameraTfe0 + 0x80 && v == 1) for (unsigned g = 0x20; g <= 0xa0; g += 0x10) if (g != 0x80 && g != 0x90) T(g) &= ~T(g + 8);
    if (o == CameraTfe0 + 0x1814 && bad != 2 && (T(0x1834) & 1)) T(0x184c) |= 1;
    if (o == CameraTfe0 + 0x1830) for (unsigned i = 0; i < 3; ++i) T(0x184c + 4 * i) &= ~T(0x1840 + 4 * i);
    if (o == CameraTfe0 + 0x3030) for (unsigned i = 0; i < 2; ++i) T(0x3028 + 4 * i) &= ~T(0x3020 + 4 * i);
    if (o == CameraTpg0 + 0x64 && (v & 1)) frame();
}
static void delay(void *c, unsigned us) {(void)c; (void)us;}
int main(void) {
    const struct CameraIo io = {0, rd, wr, delay};
    struct CameraRawResult r;
    static const uint32_t steps[] = {CameraRawOk, CameraRawCsidReset, CameraRawTfeReset, CameraRawNoFrame, CameraRawErrors, CameraRawErrors};
    for (bad = 0; bad < 6; ++bad) {
        memset(m, 0, sizeof m); frames = 0;
        const bool ok = camera_raw_capture(&io, 0x100000, 1280, 720, &r);
        assert(ok == !bad && r.step == steps[bad] && frames == (bad < 1 || bad > 2));
        assert(!(G(0x64) & 1) && !T(0x3900) && !T(0x1e60) && !(T(0x300) >> 31));       // everything stopped
        if (!bad) assert(r.address == 0x100000);
    }
    bad = 0;
    assert(!camera_raw_capture(&io, 0x100008, 1280, 720, &r) && r.step == CameraRawSize && !camera_raw_capture(&io, 0, 1281, 720, &r) && !camera_raw_capture(&io, 0, 1280, 0, &r));
    puts("camera raw path: one picture, each failure named, everything stopped after it: ok");
    return 0;
}
