// cc -Wall -Wextra -Werror -fsanitize=address,undefined -I.. -I../upstream hid_reports_host.c ../upstream/{SensorsOrient,SensorsCompass,SensorsFixed}.c -lm && ./a.out
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "SensorHidReports.h"
#include "SensorsOrient.h"
#include "SensorsCompass.h"
// Bits of each report in a descriptor: [type 0 input, 1 feature][report id].
static void measure(const uint8_t *d, uint32_t n, unsigned bits[2][4]) {
    unsigned size = 0, count = 0, id = 0, depth = 0;
    for (uint32_t i = 0; i < n;) {
        const unsigned tag = d[i] & 0xfc, len = (d[i] & 3) == 3 ? 4 : d[i] & 3;
        uint32_t v = 0;
        assert(i + 1 + len <= n);
        for (unsigned k = 0; k < len; ++k) v |= (uint32_t)d[i + 1 + k] << (8 * k);
        if (tag == 0x74) size = v;
        else if (tag == 0x94) count = v;
        else if (tag == 0x84) {id = v; assert(id && id < 4);}
        else if (tag == 0x80) bits[0][id] += size * count;
        else if (tag == 0xb0) bits[1][id] += size * count;
        else if (tag == 0xa0) ++depth;
        else if (tag == 0xc0) {assert(depth); --depth;}
        i += 1 + len;
    }
    assert(!depth);
}
static float at(const uint8_t *r, unsigned o) {float f; memcpy(&f, r + o, 4); return f;}
// The gravity CoreMotion works out from the quaternion (populateDeviceMotion), against the one the phone feels.
static void upright(const uint8_t *q, const double g[3]) {
    const double x = at(q, 0), y = at(q, 4), z = at(q, 8), w = at(q, 12);
    assert(fabs(x * x + y * y + z * z + w * w - 1) < 1e-3);
    assert(fabs(2 * (y * w - x * z) - g[0]) < 0.03 && fabs(-2 * (x * w + y * z) - g[1]) < 0.03 && fabs(2 * (x * x + y * y) - 1 - g[2]) < 0.03);
}
static void fused(void) {
    static const double pose[][3] = {{0, 0, -1}, {0, -1, 0}, {-1, 0, 0}, {1, 0, 0}, {0, -0.7071, -0.7071}, {0.5, -0.5, -0.7071}};
    for (unsigned i = 0; i < sizeof pose / sizeof *pose; ++i) {
        SnsCompass c;
        int32_t a[3], gyro[3] = {0, 0, 6554}, heading;
        uint8_t in[SNS_COMPASS_REPORT_BYTES], six[SHR_FUSED6_BYTES], nine[SHR_FUSED9_BYTES];
        sns_compass_init(&c);
        sns_compass_set_mode(&c, SNS_COMPASS_MODE_FUSION);
        for (unsigned k = 0; k < 3; ++k) a[k] = (int32_t)(pose[i][k] * 65536);
        assert(sns_compass_build_report(&c, in, &heading));      // nothing measured yet
        for (unsigned n = 0; n < 20; ++n) {
            sns_compass_set_accel(&c, a);
            sns_compass_set_gyro_ts(&c, gyro, 1000 + n * 192000ull / 1000);
            assert(!sns_compass_build_report(&c, in, &heading));
        }
        shr_fused6(six, in);
        shr_fused9(nine, in);
        assert(six[0] == 1 && six[1] == 3 && nine[0] == 1 && nine[1] == 2 && (six[2] | six[3] << 8) == (nine[3] | nine[4] << 8));
        upright(six + 1 + 0xc, pose[i]);
        upright(nine + 1 + 0x1c, pose[i]);
        assert(fabsf(at(six, 1 + 0x24) - 0.1f) < 0.01f && fabsf(at(nine, 1 + 0x34) - 0.1f) < 0.01f);       // turn rate about z
        for (unsigned k = 0; k < 3; ++k) assert(fabsf(at(six, 1 + 0x28 + 4 * k)) < 0.03f);                 // at rest
        assert(at(six, 1 + 0x34) == -1.0f && !at(six, 1 + 0x38) && at(nine, 1 + 0x64) == -1.0f && !at(nine, 1 + 0x68) && !at(nine, 1 + 0x58));
    }
}
int main(void) {
    fused();
    for (unsigned k = 0; k < SHR_KINDS; ++k) {
        unsigned bits[2][4] = {{0}};
        const ShrKind *s = shr_kind(k);
        measure(s->descriptor, s->length, bits);
        static const unsigned bytes[] = {SHR_MOTION_BYTES, SHR_MOTION_BYTES, SHR_MOTION_BYTES, SHR_ORIENT_BYTES, SHR_FUSED6_BYTES, SHR_FUSED9_BYTES};
        assert(bits[0][1] == 8u * (bytes[k] - 1));
        assert(bits[1][2] == (k == SHR_ORIENT ? 0 : 64));
    }
    assert(!shr_kind(SHR_KINDS));
    uint8_t m[SHR_MOTION_BYTES], o[SHR_ORIENT_BYTES], q[SHR_REPLY_BYTES];
    shr_motion(m, (const int32_t[]){65536, -65536, 32768});
    assert(!memcmp(m, "\1\x10\x27\0\0\xf0\xd8\xff\xff\x88\x13\0\0", 13));
    shr_motion(m, (const int32_t[]){INT32_MIN, INT32_MAX, 0});
    assert(shr_orient(o, 3, 0x0102030405060708ull) && !memcmp(o, "\1\x08\x08\7\6\5\4\3\2\1", 10));
    assert(shr_orient(o, -1, 0) && !o[1] && !shr_orient(o, 7, 0) && !shr_orient(o, -2, 0));
    assert(shr_reply(q, 0x20, 4, 1) && !memcmp(q, "\x20\4\1\0\0\0\0\0\0\0", 10) && !shr_reply(q, 1, -1, 0));
    uint32_t us = 0;
    assert(shr_interval((const uint8_t[]){2, 0x10, 0x27, 0, 0, 0, 0, 0, 0}, 9, &us) && us == 10000);
    assert(shr_interval((const uint8_t[]){0x20, 0x4e, 0, 0, 0, 0, 0, 0}, 8, &us) && us == 20000 && !shr_interval(m, 3, &us));
    char rule[1024];
    for (unsigned k = 0; k < SHR_KINDS; ++k) {
        if (k == SHR_ORIENT) continue;
        const unsigned n = shr_rule(rule, sizeof rule, k);
        assert(n && n == strlen(rule) && strstr(rule, shr_kind(k)->product) && !strncmp(rule, "<dict>", 6) && !strcmp(rule + n - 7, "</dict>"));
        assert(!shr_rule(rule, n, k) && shr_rule(rule, n + 1, k) == n);
        if (getenv("SHR_RULES")) puts(rule);
    }
    assert(!shr_rule(rule, sizeof rule, SHR_ORIENT));
    // The poses measured on this phone (s6; Android's frame, m/s2), as iOS's 16.16 g: upright, top to the left, screen up.
    static const struct {double v[3]; int state;} poses[] = {{{0.3, 7.8, 5.6}, SNO_PORTRAIT}, {{9.0, 0.4, 3.5}, SNO_LANDSCAPE_LEFT}, {{0, 0.1, 9.8}, SNO_FACE_UP},
        {{-9.0, 0.4, 3.5}, SNO_LANDSCAPE_RIGHT}, {{0.3, -7.8, 5.6}, SNO_UPSIDE_DOWN}};
    SnoState st;
    sno_init(&st);
    uint64_t t = 1000;
    for (unsigned i = 0; i < sizeof poses / sizeof *poses; ++i) {
        int got = -1;
        for (unsigned k = 0; k < 10; ++k, t += 40) {
            int32_t v[3];
            for (unsigned a = 0; a < 3; ++a) v[a] = (int32_t)(-poses[i].v[a] / 9.80665 * 65536);
            const int r = sno_update(&st, v[0], v[1], v[2], t);
            if (r >= 0) {assert(got < 0); got = r;}
        }
        assert(got == poses[i].state);
    }
    puts("sensor HID reports: PASS");
}
