/* SPDX-License-Identifier: GPL-2.0-only */
/* The first picture asked of the VPU: a small H.264 stream made here (one IDR picture, every macroblock I_PCM), so its decoded samples
 * are known exactly and no media file is needed, and the walk of one decoder session over it. */
#ifndef AMETHYST_VIDEO_TEST_H
#define AMETHYST_VIDEO_TEST_H
#include <stddef.h>
#include "QcomIrisSession.h"
#ifdef __cplusplus
extern "C" {
#endif
#define AMETHYST_VIDEO_TEST_WIDTH 256u
#define AMETHYST_VIDEO_TEST_HEIGHT 128u
#define AMETHYST_VIDEO_TEST_STREAM_MAX 65536u
#define AMETHYST_VIDEO_TEST_OUTPUTS 32u   /* IrisSession.c takes a firmware count up to 32; without VUI, H.264 assumes up to 16 references */
/* The stream in Annex B form; its bytes, 0 when capacity is too small. */
size_t amethyst_video_test_stream(uint8_t *out, size_t capacity);
/* Samples of the NV12 picture that differ from the stream's (0: exact). bytes: what may be read at nv12. */
uint32_t amethyst_video_test_compare(const uint8_t *nv12, size_t bytes, uint32_t stride, uint32_t scanlines);

struct amethyst_video_test_buffer {uint64_t device; uint8_t *cpu; uint32_t bytes; void *handle;};
struct amethyst_video_test_ops {
    struct qcom_iris_session_ops session;   /* send, allocate, release, wait, signal; the test fills in the events */
    int (*buffer)(void *context, uint32_t bytes, struct amethyst_video_test_buffer *);
    void (*free_buffer)(void *context, struct amethyst_video_test_buffer *);
    void (*sync)(void *context, struct amethyst_video_test_buffer *);           /* CPU lines written back and dropped */
    /* Sleeps with the core's lock dropped until *flag is set or milliseconds passed; true when set. */
    bool (*sleep)(void *context, volatile uint32_t *flag, unsigned milliseconds);
    void (*wake)(void *context, volatile uint32_t *flag);
};
enum amethyst_video_test_step {
    AmethystVideoTestDone = 0, AmethystVideoTestOpen, AmethystVideoTestFormat, AmethystVideoTestStartInput, AmethystVideoTestBuffers,
    AmethystVideoTestSettings, AmethystVideoTestStartOutput, AmethystVideoTestPicture, AmethystVideoTestSamples, AmethystVideoTestClose,
};
/* Why the test itself gave up, in error where the firmware reported none: the reason, with a number in the low bits. */
#define AMETHYST_VIDEO_TEST_SILENT 0xe1000000u    /* no settings within a second */
#define AMETHYST_VIDEO_TEST_SIZE 0xe2000000u      /* another picture size: width / 16 << 12 | height / 16 */
#define AMETHYST_VIDEO_TEST_COUNT 0xe3000000u     /* output buffers asked for */
#define AMETHYST_VIDEO_TEST_NO_PICTURE 0xe4000000u
#define AMETHYST_VIDEO_TEST_EMPTY 0xe5000000u
struct amethyst_video_test {
    struct amethyst_video_test_ops ops;
    struct qcom_iris_session session;
    struct qcom_iris_stream_info info;
    struct amethyst_video_test_buffer input, output[AMETHYST_VIDEO_TEST_OUTPUTS];
    volatile uint32_t changed, picture, failed;
    uint32_t picture_index, picture_bytes, error, different;
    unsigned outputs;
};
/* With the core's lock held and the session registered by the caller (add, remove). decode false: open and close only. 0, or the step
 * that failed; the session is closed and every buffer released either way. */
void amethyst_video_test_setup(struct amethyst_video_test *, const struct amethyst_video_test_ops *, uint32_t *header_id,
                               uint32_t *packet_id, uint32_t session_id, uint32_t pipes, bool vpu2);
enum amethyst_video_test_step amethyst_video_test_run(struct amethyst_video_test *, bool decode);
#ifdef __cplusplus
}
#endif
#endif
