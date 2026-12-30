/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Lightweight no-op compass fusion stub for kernel builds that omit SensorsCompass.c. */
#include "SensorsCompass.h"

void sns_compass_init(SnsCompass *s) { (void)s; }
void sns_compass_set_mode(SnsCompass *s, uint32_t m) { (void)s; (void)m; }
void sns_compass_set_default_mag_bias(SnsCompass *s, const int32_t b[3]) { (void)s; (void)b; }
int sns_compass_apply_mag_bias(const SnsCompass *s, const int32_t raw[3], int32_t out[3]) {
    (void)s;
    if (out != raw) {
        for (int i = 0; i < 3; ++i) out[i] = raw[i];
    }
    return 0;
}
int sns_compass_apply_gyro_bias(const SnsCompass *s, const int32_t raw[3], int32_t out[3]) {
    (void)s;
    if (out != raw) {
        for (int i = 0; i < 3; ++i) out[i] = raw[i];
    }
    return 0;
}
void sns_compass_reset_session(SnsCompass *s) { (void)s; }
int sns_compass_parse_mag_bias(const char *spec, int32_t out[3]) { (void)spec; out[0] = out[1] = out[2] = 0; return -1; }
int sns_compass_encode_persisted_bias(const int32_t b[3], uint8_t out[SNS_COMPASS_PERSIST_BYTES]) { (void)b; (void)out; return -1; }
int sns_compass_decode_persisted_bias(const uint8_t in[SNS_COMPASS_PERSIST_BYTES], int32_t b[3]) { (void)in; (void)b; return -1; }
int sns_compass_load_persisted_mag_bias(SnsCompass *s, const int32_t b[3]) { (void)s; (void)b; return -1; }
int sns_compass_get_persistable_bias(const SnsCompass *s, int32_t b[3]) { (void)s; (void)b; return -1; }
uint32_t sns_compass_bias_drift_mut(const int32_t l[3], const int32_t r[3]) { (void)l; (void)r; return 0; }
void sns_compass_set_accel(SnsCompass *s, const int32_t a[3]) { (void)s; (void)a; }
void sns_compass_set_gyro(SnsCompass *s, const int32_t g[3]) { (void)s; (void)g; }
void sns_compass_set_gyro_ts(SnsCompass *s, const int32_t g[3], uint64_t t) { (void)s; (void)g; (void)t; }
void sns_compass_set_mag(SnsCompass *s, const int32_t m[3], int32_t a) { (void)s; (void)m; (void)a; }
void sns_compass_set_mag_cal(SnsCompass *s, const int32_t b[3], int32_t a) { (void)s; (void)b; (void)a; }
int sns_compass_set_rotv(SnsCompass *s, const uint32_t q[4], int32_t a) { (void)s; (void)q; (void)a; return 0; }
void sns_compass_rotv_bounced(SnsCompass *s) { (void)s; }
int sns_compass_build_report(SnsCompass *s, uint8_t out[SNS_COMPASS_REPORT_BYTES], int32_t *h) { (void)s; (void)out; (void)h; return -1; }
