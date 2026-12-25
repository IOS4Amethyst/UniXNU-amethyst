/* SPDX-License-Identifier: GPL-2.0-only */
/* sources: amethyst/AmethystVideoTest.c src/IrisSession.c src/IrisHfi.c src/IrisBuffers.c deps/linux/drivers/media/platform/qcom/iris/iris_vpu_buffer.c */
/* The first-picture walk (steps 6 and 7) against a firmware that answers from sleep() and wait(), good and hostile. */
#include "../amethyst/AmethystVideoTest.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
enum {Good, ManyBuffers, Silent, NoClose, WrongSize, HugeCount, TooMany, ErrorEvent, BadIndex, BadSamples, EmptyPicture, OpenFails, NoMemory, Modes};
static unsigned mode, live, memory_left;
static bool drained;
static struct amethyst_video_test t;
static struct qcom_iris_hfi_buffer raw[64];
static unsigned raws;
static uint32_t last_type, last_port;
static uint8_t message[4096];
static struct qcom_iris_hfi_writer w;
static void add(uint32_t type, uint32_t port, uint32_t flags, uint32_t info, const void *p, uint32_t n) {qcom_iris_hfi_add(&w, type, flags, info, port, 0, p, n);}
static void begin(void) {qcom_iris_hfi_begin(&w, message, sizeof message, t.session.session_id, 1);}
static void finish(void) {assert(qcom_iris_hfi_valid(message, qcom_iris_hfi_size(&w))); qcom_iris_session_handle(&t.session, message);}
static int send(void *c, const void *m, uint32_t n)
{
    (void)c;
    if (mode == OpenFails) return -5;
    assert(qcom_iris_hfi_valid(m, n));
    for (const struct qcom_iris_hfi_packet *p = qcom_iris_hfi_next(m, NULL); p; p = qcom_iris_hfi_next(m, p)) {
        last_type = p->type; last_port = p->port;
        if (p->type == HFI_CMD_DRAIN) drained = true;
        if (p->type == HFI_CMD_BUFFER) {
            struct qcom_iris_hfi_buffer b;
            memcpy(&b, p->payload, sizeof b);
            if (b.type == HFI_BUFFER_RAW) {assert(raws < 64); raw[raws++] = b;}
        }
    }
    return 0;
}
static int allocate(void *c, uint32_t n, uint64_t *a, void **h)
{
    (void)c; (void)n;
    if (!memory_left) return -12;
    --memory_left; ++live;
    *h = malloc(1); *a = 0x30000000 + (uint64_t)live * 0x1000000;
    return 0;
}
static void release(void *c, void *h) {(void)c; free(h); --live;}
static bool wait(void *c, struct qcom_iris_session *s, unsigned ms)
{
    (void)c; (void)ms;
    if (mode == Silent || mode == NoClose) return false;
    begin(); add(last_type, last_port, HFI_FW_FLAGS_SUCCESS, HFI_PAYLOAD_NONE, NULL, 0); finish();
    return s->responded;
}
static void signal(void *c, struct qcom_iris_session *s) {(void)c; (void)s;}
static int buffer(void *c, uint32_t n, struct amethyst_video_test_buffer *b)
{
    (void)c;
    if (!memory_left) return -12;
    --memory_left; ++live;
    static uint64_t at = 0x80000000;
    *b = (struct amethyst_video_test_buffer){at, calloc(1, n), n, NULL};
    b->handle = b->cpu; at += (n + 4095) & ~4095u;
    return 0;
}
static void free_buffer(void *c, struct amethyst_video_test_buffer *b) {(void)c; free(b->cpu); memset(b, 0, sizeof *b); --live;}
static void sync_(void *c, struct amethyst_video_test_buffer *b) {(void)c; (void)b;}
/* the picture the stream holds, by the formula of AmethystVideoTest.c */
static void paint(uint8_t *p, uint32_t stride, uint32_t lines)
{
    for (uint32_t y = 0; y < 128; ++y) for (uint32_t x = 0; x < 256; ++x) p[y * stride + x] = (uint8_t)(16 + (x * 3 + y * 5) % 220);
    for (uint32_t y = 0; y < 64; ++y) for (uint32_t x = 0; x < 128; ++x) {
        p[(lines + y) * stride + 2 * x] = (uint8_t)(16 + (x * 2 + y * 9) % 224);
        p[(lines + y) * stride + 2 * x + 1] = (uint8_t)(16 + (x * 7 + y) % 224);
    }
}
static bool sleep_(void *c, volatile uint32_t *flag, unsigned ms)
{
    (void)c; (void)ms;
    if (*flag) return true;
    if (mode == Silent) return false;
    if (flag == &t.changed) {
        const uint32_t size = mode == WrongSize ? 0xffffffffu : 256u << 16 | 128, crop[2] = {0, 0}, depth = 8u << 16 | 8,
                       frames = HFI_BITMASK_FRAME_MBS_ONLY_FLAG, min = mode == HugeCount ? 0xffffffffu : mode == TooMany ? 33 : mode == ManyBuffers ? 32 : 4;
        begin();
        if (mode == ErrorEvent) add(HFI_ERROR_FATAL, HFI_PORT_NONE, 0, HFI_PAYLOAD_NONE, NULL, 0);
        add(HFI_PROP_BITSTREAM_RESOLUTION, HFI_PORT_BITSTREAM, 0, HFI_PAYLOAD_U32, &size, 4);
        add(HFI_PROP_CROP_OFFSETS, HFI_PORT_BITSTREAM, 0, HFI_PAYLOAD_64_PACKED, crop, 8);
        add(HFI_PROP_LUMA_CHROMA_BIT_DEPTH, HFI_PORT_BITSTREAM, 0, HFI_PAYLOAD_U32, &depth, 4);
        add(HFI_PROP_CODED_FRAMES, HFI_PORT_BITSTREAM, 0, HFI_PAYLOAD_U32, &frames, 4);
        add(HFI_PROP_BUFFER_FW_MIN_OUTPUT_COUNT, HFI_PORT_BITSTREAM, 0, HFI_PAYLOAD_U32, &min, 4);
        add(HFI_CMD_SETTINGS_CHANGE, HFI_PORT_BITSTREAM, HFI_FW_FLAGS_SUCCESS, HFI_PAYLOAD_NONE, NULL, 0);
        finish();
    } else {
        assert(drained && raws);
        struct qcom_iris_hfi_buffer b = raw[1];
        paint(t.output[1].cpu, t.info.output_width, t.info.output_height);
        if (mode == BadSamples) t.output[1].cpu[777] ^= 1;
        b.data_size = mode == EmptyPicture ? 0 : b.buffer_size;
        b.flags = HFI_BUF_FW_FLAG_LAST;
        if (mode == BadIndex) b.index = 4000;
        begin(); add(HFI_CMD_BUFFER, HFI_PORT_RAW, HFI_FW_FLAGS_SUCCESS, HFI_PAYLOAD_STRUCTURE, &b, sizeof b); finish();
    }
    return *flag != 0;
}
static void wake(void *c, volatile uint32_t *f) {(void)c; (void)f;}
int main(void)
{
    const struct amethyst_video_test_ops ops = {{NULL, send, allocate, release, wait, signal, NULL, NULL, NULL, NULL}, buffer, free_buffer, sync_, sleep_, wake};
    static const unsigned expect[Modes] = {[Good] = AmethystVideoTestDone, [Silent] = AmethystVideoTestSettings, [NoClose] = AmethystVideoTestClose,
        [WrongSize] = AmethystVideoTestSettings, [HugeCount] = AmethystVideoTestSettings, [TooMany] = AmethystVideoTestSettings, [ErrorEvent] = AmethystVideoTestSettings,
        [BadIndex] = AmethystVideoTestPicture, [BadSamples] = AmethystVideoTestSamples, [EmptyPicture] = AmethystVideoTestPicture,
        [OpenFails] = AmethystVideoTestOpen};
    uint32_t header = 0, packet = 0;
    for (mode = 0; mode < NoMemory; ++mode) {
        memory_left = 1000; raws = 0; drained = false;
        amethyst_video_test_setup(&t, &ops, &header, &packet, 1, 2, true);
        const unsigned step = amethyst_video_test_run(&t, true);
        if (step != expect[mode]) {printf("mode %u: step %u, expected %u\n", mode, step, expect[mode]); return 1;}
        assert(!live);
        if (mode == Silent) assert(t.error == AMETHYST_VIDEO_TEST_SILENT);
        if (mode == EmptyPicture) assert(t.error == AMETHYST_VIDEO_TEST_EMPTY);
        assert((step == AmethystVideoTestSettings || step == AmethystVideoTestPicture) == !!t.error);   /* those two never fail without a reason */
        if (mode == BadSamples) assert(t.different == 1);
    }
    for (unsigned n = 0; n < 40; ++n) {   /* memory runs out at every allocation in turn */
        mode = Good; memory_left = n; raws = 0; drained = false;
        amethyst_video_test_setup(&t, &ops, &header, &packet, 1, 2, true);
        const unsigned step = amethyst_video_test_run(&t, true);
        assert(!live && (step || n > 5));
    }
    memory_left = 1000; mode = Good;
    amethyst_video_test_setup(&t, &ops, &header, &packet, 1, 2, true);
    assert(!amethyst_video_test_run(&t, false) && !live);
    puts("amethyst test: one picture exact, open and close, silent and hostile firmware, no memory: ok");
    return 0;
}
