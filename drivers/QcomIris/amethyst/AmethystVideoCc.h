/* SPDX-License-Identifier: GPL-2.0-only */
/* SM7635 (volcano / milos) video clocks, PLL0 and the GDSC domains MVS0C and MVS0; from marble's MarbleVideoCc (GPL-2.0-only). */
#ifndef AMETHYST_VIDEO_CC_H
#define AMETHYST_VIDEO_CC_H
#include <stdbool.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
#define AMETHYST_VIDEO_GCC_BASE 0x00100000ULL
#define AMETHYST_VIDEO_GCC_SIZE 0x001f4200ULL
#define AMETHYST_VIDEO_CC_BASE 0x0aaf0000ULL
#define AMETHYST_VIDEO_CC_SIZE 0x00010000ULL

enum amethyst_video_cc_window {AmethystVideoGcc, AmethystVideoCc};
enum amethyst_video_cc_step {
    AmethystVideoStepNone, AmethystVideoStepMvs0cGdsc, AmethystVideoStepAxiClock, AmethystVideoStepPll0Lock,
    AmethystVideoStepRcg, AmethystVideoStepCtrlClock, AmethystVideoStepMvs0Gdsc, AmethystVideoStepHwClock, AmethystVideoStepHwMode, AmethystVideoStepPll0Busy,
};

struct amethyst_video_cc_io {
    void *context;
    uint32_t (*read)(void *context, enum amethyst_video_cc_window, uint32_t offset);
    void (*write)(void *context, enum amethyst_video_cc_window, uint32_t offset, uint32_t value);
    void (*delay_us)(void *context, unsigned us);
};

struct amethyst_video_cc_state {
    bool configured, controller_on, hardware_on;
    uint32_t mvs0_hz, mvs0_div, mvs0c_div;
    uint32_t failed_step, failed_value;
};

bool amethyst_video_cc_mvs0_rate_supported(uint32_t hz);
bool amethyst_video_cc_configure(const struct amethyst_video_cc_io *, struct amethyst_video_cc_state *, uint32_t mvs0_hz);
bool amethyst_video_cc_controller_on(const struct amethyst_video_cc_io *, struct amethyst_video_cc_state *);
bool amethyst_video_cc_hardware_on(const struct amethyst_video_cc_io *, struct amethyst_video_cc_state *);
bool amethyst_video_cc_hardware_mode(const struct amethyst_video_cc_io *, struct amethyst_video_cc_state *, bool hardware);
void amethyst_video_cc_hardware_off(const struct amethyst_video_cc_io *, struct amethyst_video_cc_state *);
void amethyst_video_cc_controller_off(const struct amethyst_video_cc_io *, struct amethyst_video_cc_state *);
#ifdef __cplusplus
}
#endif
#endif
