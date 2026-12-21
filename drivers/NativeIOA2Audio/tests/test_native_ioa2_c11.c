// SPDX-License-Identifier: BSD-2-Clause-Patent
// Pure-C11 header compatibility check for NativeIOA2Audio.h and NativeIOA2Core.h.
#include "NativeIOA2Audio.h"
#include "NativeIOA2Core.h"

int native_ioa2_c11_header_check(void) {
    struct NativeIOA2Config cfg;
    native_ioa2_config_init_defaults(&cfg);
    if (cfg.initial_route != NATIVE_IOA2_ROUTE_SPEAKER) return 1;
    if (cfg.endpoint_mask != NATIVE_IOA2_EP_ALL) return 2;
    if (cfg.enable_actuator) return 3;
    if (cfg.enable_zts_slew != 0u) return 4;
    if (native_ioa2_volume_q15(0u) != 0u) return 5;
    if (native_ioa2_volume_q15(100u) != 32768u) return 6;
    return 0;
}
