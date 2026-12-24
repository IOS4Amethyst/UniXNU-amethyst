/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The order of the video bring-up: each step runs only when every one before it passed in this boot, a failure undoes what the earlier
 * steps left in place (latest first), and a limit below the last step undoes everything at its end, so only the last step leaves the
 * hardware in use. No hardware access here. */
#ifndef AMETHYST_VIDEO_STAGE_H
#define AMETHYST_VIDEO_STAGE_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
enum amethyst_video_stage {
    AmethystVideoOff = 0,
    AmethystVideoSurvey = 1,     /* reads and logs only */
    AmethystVideoPower = 2,      /* rails, clocks, power domains, then all off again */
    AmethystVideoDomain = 3,     /* a context bank of its own for the two streams */
    AmethystVideoFirmware = 4,   /* the image authenticated and started, then shut down */
    AmethystVideoInit = 5,       /* the HFI handshake: init answered, image version */
    AmethystVideoSession = 6,    /* an H.264 session opened and closed */
    AmethystVideoPicture = 7,    /* one picture decoded and compared */
    AmethystVideoService = 8,    /* VideoToolbox's service published */
};
struct amethyst_video_steps {
    void *context;
    int (*run)(void *context, unsigned stage);     /* 0, or an error; a failing step has cleaned up after itself */
    void (*undo)(void *context, unsigned stage);
};
struct amethyst_video_result {unsigned limit, passed, failed, undone; int error;};   /* undone: a bit per step */
/* limit: the switch's value; anything that is not a step is off, not "everything". */
struct amethyst_video_result amethyst_video_run(const struct amethyst_video_steps *, uint32_t limit);
#ifdef __cplusplus
}
#endif
#endif
