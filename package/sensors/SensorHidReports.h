// SPDX-License-Identifier: BSD-2-Clause-Patent
// What our motion HID devices look like and how their reports are packed; no kernel calls, so tests/hid_reports_host.c checks it on the PC.
// Descriptors and report layout from UniXNU/QcomQshSensors FuxiSensorsHidLog.c (the same iOS build).
#ifndef SENSOR_HID_REPORTS_H
#define SENSOR_HID_REPORTS_H
#include <stddef.h>
#include <stdint.h>
enum {SHR_ACCEL = 0, SHR_GYRO = 1, SHR_MAG = 2, SHR_ORIENT = 3, SHR_FUSED6 = 4, SHR_FUSED9 = 5, SHR_KINDS = 6};      // 0..2 as in PaganiSensors.h
enum {SHR_MOTION_BYTES = 13, SHR_ORIENT_BYTES = 10, SHR_REPLY_BYTES = 10, SHR_FUSED6_BYTES = 61, SHR_FUSED9_BYTES = 109, SHR_COMPASS_BYTES = 88};

// Feature report 2: report interval and report latency (us), written by the event driver with what iOS wants.
#define SHR_INTERVAL 0x85, 0x02, 0x05, 0x20, 0x0a, 0x0e, 0x03, 0x0a, 0x1b, 0x03, 0x15, 0x00, 0x27, 0xff, 0xff, 0xff, 0x7f, 0x55, 0x00, 0x75, 0x20, 0x95, 0x02, 0xb1, 0x02
// Input report 1: three 32-bit axes in 1/10000.
#define SHR_MOTION(usage, x) 0x06, 0x00, 0xff, 0x09, usage, 0xa1, 0x01, SHR_INTERVAL, 0x85, 0x01, 0x05, 0x20, 0x0a, x, 0x04, 0x0a, (x) + 1, 0x04, 0x0a, (x) + 2, 0x04, \
    0x17, 0x00, 0x00, 0x00, 0x80, 0x27, 0xff, 0xff, 0xff, 0x7f, 0x55, 0x0c, 0x75, 0x20, 0x95, 0x03, 0x81, 0x02, 0xc0
static const uint8_t kShrAccel[] = {SHR_MOTION(0x03, 0x53)};
static const uint8_t kShrGyro[] = {SHR_MOTION(0x09, 0x57)};
static const uint8_t kShrMag[] = {SHR_MOTION(0x0a, 0x85)};
// Orientation: input report 1, one bit per state (0xff0c / 0x64 + state), then 8 bytes of time in us (0xff15 / 2).
static const uint8_t kShrOrient[] = {
    0x05, 0x20, 0x09, 0x8a, 0xa1, 0x01, 0x85, 0x01, 0x06, 0x0c, 0xff, 0x19, 0x64, 0x29, 0x6a, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x07, 0x81, 0x02,
    0x75, 0x01, 0x95, 0x01, 0x81, 0x03, 0x06, 0x00, 0xff, 0x09, 0x23, 0xa1, 0x00, 0x15, 0x00, 0x26, 0xff, 0x00, 0x06, 0x15, 0xff, 0x09, 0x02,
    0x95, 0x08, 0x75, 0x08, 0x81, 0x02, 0xc0, 0xc0};
// Device motion, which Apple's motion processor works out and CoreMotion only passes on: 0xff0c / 5 attitude, turn rate and movement (Measure, the
// home screen), 0xff0c / 4 the same with a compass (Compass). Input report 1 is one vendor message (0xff00 / 0x23) of n bytes.
#define SHR_FUSED(usage, n) 0x06, 0x0c, 0xff, 0x09, usage, 0xa1, 0x01, SHR_INTERVAL, 0x85, 0x01, 0x06, 0x00, 0xff, 0x09, 0x23, 0xa1, 0x00, 0x06, 0x0c, 0xff, 0x09, usage, \
    0x15, 0x00, 0x26, 0xff, 0x00, 0x75, 0x08, 0x95, n, 0x81, 0x02, 0xc0, 0xc0
static const uint8_t kShrFused6[] = {SHR_FUSED(0x05, SHR_FUSED6_BYTES - 1)};
static const uint8_t kShrFused9[] = {SHR_FUSED(0x04, SHR_FUSED9_BYTES - 1)};

typedef struct {const uint8_t *descriptor; uint32_t length; uint16_t page, usage; const char *product;} ShrKind;
static inline const ShrKind *shr_kind(unsigned kind) {
    static const ShrKind kinds[SHR_KINDS] = {
        {kShrAccel, sizeof kShrAccel, 0xff00, 0x03, "Accelerometer"}, {kShrGyro, sizeof kShrGyro, 0xff00, 0x09, "Gyroscope"},
        {kShrMag, sizeof kShrMag, 0xff00, 0x0a, "Compass"}, {kShrOrient, sizeof kShrOrient, 0x0020, 0x8a, "Orientation"},
        {kShrFused6, sizeof kShrFused6, 0xff0c, 0x05, "Device Motion"}, {kShrFused9, sizeof kShrFused9, 0xff0c, 0x04, "Device Motion North"}};
    return kind < SHR_KINDS ? &kinds[kind] : NULL;
}
// iOS starts its event driver only for devices a matching rule names, and no rule of its own names Apple's motion usages without Apple's motion
// processor: an app then finds no accelerometer ("service is not ready"). One rule per motion device, for IOHIDFamily's own driver, tied to our
// product names. The orientation has a driver already. Rules as in UniXNU/QcomQshSensors SensorsHid.c. Returns the length, 0 if it does not fit.
static inline unsigned shr_rule(char *out, size_t room, unsigned kind) {
    const ShrKind *k = shr_kind(kind);
    if (!k || kind == SHR_ORIENT) return 0;
    const int n = snprintf(out, room, "<dict><key>IOClass</key><string>IOHIDEventDriver</string><key>IOProviderClass</key><string>IOHIDInterface</string>"
        "<key>CFBundleIdentifier</key><string>com.apple.iokit.IOHIDFamily</string><key>IOProbeScore</key><integer>6000</integer>"
        "<key>IOPropertyMatch</key><dict><key>Product</key><string>%s</string><key>Transport</key><string>ADSP</string></dict>"
        "<key>DeviceUsagePairs</key><array><dict><key>DeviceUsagePage</key><integer>%u</integer><key>DeviceUsage</key><integer>%u</integer></dict></array></dict>",
        k->product, k->page, k->usage);
    return n > 0 && (size_t)n < room ? (unsigned)n : 0;
}
static inline void shr_put(uint8_t *out, uint64_t v, unsigned bytes) {for (unsigned i = 0; i < bytes; ++i) out[i] = (uint8_t)(v >> (8 * i));}
static inline void shr_motion(uint8_t out[SHR_MOTION_BYTES], const int32_t q16[3]) {
    out[0] = 1;
    for (unsigned i = 0; i < 3; ++i) shr_put(out + 1 + 4 * i, (uint32_t)(int32_t)((int64_t)q16[i] * 10000 / 65536), 4);
}
// state -1: no bit (sent before a replay, so that the repeated state is a change again)
static inline int shr_orient(uint8_t out[SHR_ORIENT_BYTES], int state, uint64_t us) {
    if (state < -1 || state > 6) return 0;
    out[0] = 1;
    out[1] = state < 0 ? 0 : (uint8_t)(1u << state);
    shr_put(out + 2, us, 8);
    return 1;
}
// CoreMotion's question for the last orientation: its command byte back, the state, the time.
static inline int shr_reply(uint8_t out[SHR_REPLY_BYTES], uint8_t command, int state, uint64_t us) {
    if (state < 0 || state > 6) return 0;
    out[0] = command;
    out[1] = (uint8_t)state;
    shr_put(out + 2, us, 8);
    return 1;
}
// Both device motion reports of this iOS (CoreMotion CLSensorFusionServiceSPU::populateDeviceMotion, 24A446) from the older 88 byte one that
// upstream/SensorsCompass.c writes: [0] type 2, [1] calibration, [2] flags, [4] 8 bytes, [0xc] 1.0, then floats: [0x10] field, [0x1c] quaternion,
// [0x2c] turn rate (rad/s), [0x38] movement (g), [0x44] heading, [0x48] its error, [0x4c] field offset.
//   type 2, 108 bytes: the same, longer by [0x58] three floats, [0x64] two; -1 and 0 are CoreMotion's own "not known" for those two
//   type 3, 60 bytes: [1] flags, [4] 8 bytes, [0xc] quaternion, [0x1c] turn rate, [0x28] movement, [0x34] the two floats
static inline void shr_fused9(uint8_t out[SHR_FUSED9_BYTES], const uint8_t in[SHR_COMPASS_BYTES]) {
    out[0] = 1;
    for (unsigned i = 0; i < SHR_FUSED9_BYTES - 1; ++i) out[1 + i] = i < SHR_COMPASS_BYTES ? in[i] : 0;
    shr_put(out + 1 + 0x64, 0xbf800000u, 4);
}
static inline void shr_fused6(uint8_t out[SHR_FUSED6_BYTES], const uint8_t in[SHR_COMPASS_BYTES]) {
    for (unsigned i = 0; i < SHR_FUSED6_BYTES; ++i) out[i] = 0;
    out[0] = 1;
    out[1] = 3;
    out[2] = in[2];
    out[3] = in[3];
    for (unsigned i = 0; i < 8; ++i) out[1 + 4 + i] = in[4 + i];
    for (unsigned i = 0; i < 40; ++i) out[1 + 0xc + i] = in[0x1c + i];
    shr_put(out + 1 + 0x34, 0xbf800000u, 4);
}
// The interval in a feature report, with or without its report number in front.
static inline int shr_interval(const uint8_t *r, size_t length, uint32_t *us) {
    if (length >= 9 && r[0] == 2) {++r; --length;}
    if (length < 4) return 0;
    *us = (uint32_t)r[0] | (uint32_t)r[1] << 8 | (uint32_t)r[2] << 16 | (uint32_t)r[3] << 24;
    return 1;
}
#endif
