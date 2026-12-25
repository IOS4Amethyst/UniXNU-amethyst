/* SPDX-License-Identifier: GPL-2.0-only */
#include "AmethystVideoTest.h"
#include <string.h>

/* ---- the stream (ITU-T H.264 7.3) ---- */
static uint8_t luma(uint32_t x, uint32_t y) {return (uint8_t)(16 + (x * 3 + y * 5) % 220);}
static uint8_t chroma(uint32_t x, uint32_t y, unsigned v) {return (uint8_t)(16 + (x * (v ? 7 : 2) + y * (v ? 1 : 9)) % 224);}

struct bits {uint8_t *out; size_t at, capacity; unsigned zeros, count; uint8_t byte; bool full;};
static void raw(struct bits *b, uint8_t v) {if (b->at < b->capacity) b->out[b->at++] = v; else b->full = true;}
static void byte(struct bits *b, uint8_t v)
{
    if (b->zeros == 2 && v <= 3) {raw(b, 3); b->zeros = 0;}   /* emulation prevention */
    raw(b, v);
    b->zeros = v ? 0 : b->zeros + 1;
}
static void put(struct bits *b, unsigned n, uint32_t v)
{
    while (n--) {
        b->byte = (uint8_t)(b->byte << 1 | ((v >> n) & 1));
        if (++b->count == 8) {byte(b, b->byte); b->count = 0; b->byte = 0;}
    }
}
static void ue(struct bits *b, uint32_t v)
{
    unsigned n = 0;
    ++v;
    while (v >> n > 1) ++n;
    put(b, n, 0);
    put(b, n + 1, v);
}
static void begin(struct bits *b, uint8_t header) {raw(b, 0); raw(b, 0); raw(b, 0); raw(b, 1); raw(b, header); b->zeros = 0;}
static void end(struct bits *b) {put(b, 1, 1); while (b->count) put(b, 1, 0);}

size_t amethyst_video_test_stream(uint8_t *out, size_t capacity)
{
    struct bits b = {.out = out, .capacity = capacity};
    const uint32_t mw = AMETHYST_VIDEO_TEST_WIDTH / 16, mh = AMETHYST_VIDEO_TEST_HEIGHT / 16;
    begin(&b, 0x67);          /* sequence: constrained baseline, level 3 */
    put(&b, 8, 66); put(&b, 8, 0xc0); put(&b, 8, 30);
    ue(&b, 0); ue(&b, 0); ue(&b, 2);          /* id, frame number bits, order count type 2 */
    ue(&b, 1); put(&b, 1, 0);                 /* one reference, no gaps */
    ue(&b, mw - 1); ue(&b, mh - 1);
    put(&b, 1, 1); put(&b, 1, 1); put(&b, 1, 0); put(&b, 1, 0);   /* frames only, direct 8x8, no crop, no VUI */
    end(&b);
    begin(&b, 0x68);          /* picture parameters: CAVLC */
    ue(&b, 0); ue(&b, 0); put(&b, 1, 0); put(&b, 1, 0); ue(&b, 0); ue(&b, 0); ue(&b, 0); put(&b, 1, 0); put(&b, 2, 0);
    ue(&b, 0); ue(&b, 0); ue(&b, 0);          /* QP and chroma offsets 0 */
    put(&b, 1, 1); put(&b, 1, 0); put(&b, 1, 0);   /* deblocking control present */
    end(&b);
    begin(&b, 0x65);          /* the IDR slice */
    ue(&b, 0); ue(&b, 7); ue(&b, 0); put(&b, 4, 0); ue(&b, 0);   /* first macroblock, I, parameters, frame number, IDR id */
    put(&b, 1, 0); put(&b, 1, 0);             /* reference marking */
    ue(&b, 0); ue(&b, 1);                     /* QP delta 0, deblocking off */
    for (uint32_t my = 0; my < mh; ++my) {
        for (uint32_t mx = 0; mx < mw; ++mx) {
            ue(&b, 25);                       /* I_PCM */
            while (b.count) put(&b, 1, 0);
            for (uint32_t y = 0; y < 16; ++y) for (uint32_t x = 0; x < 16; ++x) byte(&b, luma(mx * 16 + x, my * 16 + y));
            for (unsigned v = 0; v < 2; ++v)
                for (uint32_t y = 0; y < 8; ++y) for (uint32_t x = 0; x < 8; ++x) byte(&b, chroma(mx * 8 + x, my * 8 + y, v));
        }
    }
    end(&b);
    return b.full ? 0 : b.at;
}

uint32_t amethyst_video_test_compare(const uint8_t *nv12, size_t bytes, uint32_t stride, uint32_t scanlines)
{
    const uint32_t w = AMETHYST_VIDEO_TEST_WIDTH, h = AMETHYST_VIDEO_TEST_HEIGHT;
    if (!nv12 || stride < w || scanlines < h || bytes < (size_t)stride * scanlines + (size_t)stride * (h / 2)) return w * h * 3 / 2;
    uint32_t different = 0;
    for (uint32_t y = 0; y < h; ++y) for (uint32_t x = 0; x < w; ++x) different += nv12[(size_t)y * stride + x] != luma(x, y);
    const uint8_t *c = nv12 + (size_t)stride * scanlines;
    for (uint32_t y = 0; y < h / 2; ++y)
        for (uint32_t x = 0; x < w; ++x) different += c[(size_t)y * stride + x] != chroma(x / 2, y, x & 1);
    return different;
}

/* ---- the session ---- */
/* The session is the test's member, found from it in the events. */
static struct amethyst_video_test *of(struct qcom_iris_session *s)
{
    return (struct amethyst_video_test *)(void *)((uint8_t *)s - __builtin_offsetof(struct amethyst_video_test, session));
}
static void wake(struct amethyst_video_test *t, volatile uint32_t *flag) {*flag = 1; t->ops.wake(t->ops.session.context, flag);}
static void on_failed(void *c, struct qcom_iris_session *s, uint32_t error)
{
    (void)c;
    struct amethyst_video_test *t = of(s);
    t->error = error; t->failed = 1;
    wake(t, &t->changed); wake(t, &t->picture);
}
static void on_change(void *c, struct qcom_iris_session *s, const struct qcom_iris_stream_info *info)
{
    (void)c;
    struct amethyst_video_test *t = of(s);
    t->info = *info;
    wake(t, &t->changed);
}
static void on_output(void *c, struct qcom_iris_session *s, const struct qcom_iris_frame *f)
{
    (void)c;
    struct amethyst_video_test *t = of(s);
    if (t->picture || f->index >= t->outputs) return;
    if (f->error) t->error = 0x10000u | f->hfi_flags;
    if (!f->data_size && !f->last) return;
    t->picture_index = f->index;
    t->picture_bytes = f->data_size;
    wake(t, &t->picture);
}

void amethyst_video_test_setup(struct amethyst_video_test *t, const struct amethyst_video_test_ops *ops, uint32_t *header_id,
                               uint32_t *packet_id, uint32_t session_id, uint32_t pipes, bool vpu2)
{
    memset(t, 0, sizeof *t);
    t->ops = *ops;
    t->ops.session.input_done = 0;
    t->ops.session.output_done = on_output;
    t->ops.session.settings_change = on_change;
    t->ops.session.failed = on_failed;
    qcom_iris_session_init(&t->session, &t->ops.session, header_id, packet_id, session_id, false, QcomIrisCodecH264, pipes);
    t->session.vpu2 = vpu2;
}

static enum amethyst_video_test_step gave_up(struct amethyst_video_test *t, enum amethyst_video_test_step step, uint32_t reason)
{
    if (!t->error) t->error = reason;
    t->picture = 1;   /* the buffers the stop flushes are no pictures and no errors */
    return step;
}
static enum amethyst_video_test_step decode(struct amethyst_video_test *t)
{
    struct qcom_iris_session *s = &t->session;
    void *c = t->ops.session.context;
    if (qcom_iris_decoder_set_format(s, AMETHYST_VIDEO_TEST_WIDTH, AMETHYST_VIDEO_TEST_HEIGHT)) return AmethystVideoTestFormat;
    if (t->ops.buffer(c, AMETHYST_VIDEO_TEST_STREAM_MAX, &t->input)) return AmethystVideoTestBuffers;
    const size_t bytes = amethyst_video_test_stream(t->input.cpu, t->input.bytes);
    if (!bytes) return AmethystVideoTestBuffers;
    t->ops.sync(c, &t->input);
    if (qcom_iris_decoder_start_input(s)) return AmethystVideoTestStartInput;
    if (qcom_iris_session_queue_input(s, 0, t->input.device, t->input.bytes, 0, (uint32_t)bytes, 1, 0)) return AmethystVideoTestStartInput;
    if (!t->ops.sleep(c, &t->changed, 1000)) return gave_up(t, AmethystVideoTestSettings, AMETHYST_VIDEO_TEST_SILENT);
    if (t->failed || !t->info.supported || t->info.coded_width != AMETHYST_VIDEO_TEST_WIDTH || t->info.coded_height != AMETHYST_VIDEO_TEST_HEIGHT)
        return gave_up(t, AmethystVideoTestSettings, AMETHYST_VIDEO_TEST_SIZE | (t->info.coded_width / 16 & 0xfff) << 12 | (t->info.coded_height / 16 & 0xfff));
    unsigned want = t->info.output_min_count;
    if (!want || want > AMETHYST_VIDEO_TEST_OUTPUTS || !t->info.output_size)
        return gave_up(t, AmethystVideoTestSettings, AMETHYST_VIDEO_TEST_COUNT | (want & 0xffffff));
    for (; t->outputs < want; ++t->outputs) {
        struct amethyst_video_test_buffer *b = &t->output[t->outputs];
        if (t->ops.buffer(c, t->info.output_size, b)) return AmethystVideoTestBuffers;
        t->ops.sync(c, b);
    }
    if (qcom_iris_decoder_start_output(s, t->info.output_width, t->info.output_height)) return AmethystVideoTestStartOutput;
    for (unsigned i = 0; i < t->outputs; ++i)
        if (qcom_iris_session_queue_output(s, i, t->output[i].device, t->info.output_size)) return AmethystVideoTestStartOutput;
    /* one picture is all there is: the drain makes the firmware give it back */
    if (qcom_iris_decoder_drain(s)) return AmethystVideoTestStartOutput;
    if (!t->ops.sleep(c, &t->picture, 1000)) return gave_up(t, AmethystVideoTestPicture, AMETHYST_VIDEO_TEST_NO_PICTURE);
    if (t->failed || t->error || !t->picture_bytes) return gave_up(t, AmethystVideoTestPicture, AMETHYST_VIDEO_TEST_EMPTY);
    struct amethyst_video_test_buffer *p = &t->output[t->picture_index];
    t->ops.sync(c, p);
    t->different = amethyst_video_test_compare(p->cpu, p->bytes, t->info.output_width, t->info.output_height);
    return t->different ? AmethystVideoTestSamples : AmethystVideoTestDone;
}

enum amethyst_video_test_step amethyst_video_test_run(struct amethyst_video_test *t, bool pictures)
{
    struct qcom_iris_session *s = &t->session;
    void *c = t->ops.session.context;
    if (qcom_iris_session_open(s)) return AmethystVideoTestOpen;
    enum amethyst_video_test_step step = pictures ? decode(t) : AmethystVideoTestDone;
    if (s->state == QcomIrisStreaming || s->state == QcomIrisOutputStreaming) qcom_iris_session_stop(s, false);
    if (s->state == QcomIrisStreaming || s->state == QcomIrisInputStreaming) qcom_iris_session_stop(s, true);
    if (qcom_iris_session_close(s) && !step) step = AmethystVideoTestClose;
    /* The firmware has answered the close (or is about to be shut down with the core): its buffers go last. */
    if (t->input.handle) t->ops.free_buffer(c, &t->input);
    for (unsigned i = 0; i < AMETHYST_VIDEO_TEST_OUTPUTS; ++i) if (t->output[i].handle) t->ops.free_buffer(c, &t->output[i]);
    return step;
}
