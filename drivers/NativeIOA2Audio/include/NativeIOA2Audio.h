// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef NATIVE_IOA2_AUDIO_H
#define NATIVE_IOA2_AUDIO_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Default stream timing and ring geometry (48 kHz LPCM, 16-bit signed packed).
enum {
    NATIVE_IOA2_RATE = 48000u,
    // 8192 frames = 32 KiB for stereo int16 (power of two). 4096 was too small for a reader 2080 frames behind when iOS writes 2048 at
    // a time, 144 ahead: 176 frames wrapped over sound not played yet (kaud112: 25 gaps a second, 170 frames each).
    // Absorbs 2x1024 CoreAudio write-ahead and 3-wrap ZTS slew without wrap collisions.
    NATIVE_IOA2_RING_FRAMES = 8192u,
    NATIVE_IOA2_DEFAULT_OUT_LATENCY_FRAMES = 3360u,      // 1440 steady lag + 4*480 DSP flight (70.0 ms)
    NATIVE_IOA2_DEFAULT_OUT_SAFETY_FRAMES = 144u,        // 3.0 ms
    NATIVE_IOA2_DEFAULT_IN_LATENCY_FRAMES = 960u,        // 20.0 ms
    NATIVE_IOA2_DEFAULT_IN_SAFETY_FRAMES = 144u,         // 3.0 ms
    NATIVE_IOA2_DEFAULT_ACTUATOR_LATENCY_FRAMES = 240u,  // 5.0 ms
    NATIVE_IOA2_DEFAULT_ACTUATOR_SAFETY_FRAMES = 144u,   // 3.0 ms
    NATIVE_IOA2_DEFAULT_ACTUATOR_BUCKET_FRAMES = 369u,   // ~7.6875 ms envelope bucket
    NATIVE_IOA2_DEFAULT_ACTUATOR_NOISE_FLOOR = 128u,

    NATIVE_IOA2_ROUTE_NONE = 0u,
    NATIVE_IOA2_ROUTE_SPEAKER = 1u,
    NATIVE_IOA2_ROUTE_RECEIVER = 2u,

    NATIVE_IOA2_EP_SPEAKER = 1u << 0,
    NATIVE_IOA2_EP_RECEIVER = 1u << 1,
    NATIVE_IOA2_EP_MIC = 1u << 2,
    NATIVE_IOA2_EP_ALL = NATIVE_IOA2_EP_SPEAKER | NATIVE_IOA2_EP_RECEIVER | NATIVE_IOA2_EP_MIC,
};
// The Speaker's quick start (NativeIOA2Core.h, struct NativeIOA2Slew).
enum {
    NATIVE_IOA2_QUICK_STAMPS = 20u,          // stamps with an early time; from the last one on all are NATIVE_IOA2_QUICK_REST frames early
    NATIVE_IOA2_QUICK_REST = 331u,           // 7 ms
    NATIVE_IOA2_QUICK_WAIT = 7200u,          // 150 ms: a stamp is shown at the latest this long after the one before, if iOS writes nothing
    NATIVE_IOA2_INTAKE_FRAMES = 16384u,
};

// What iOS wrote before its clock was right, taken out of the Speaker's ring as it comes (native_ioa2_intake_run). iOS's positions then jump
// ahead once: its sound goes on at join. The reader plays [from, to) directly before join, so nothing is lost or silent in between.
struct NativeIOA2Intake {
    volatile uint32_t done;    // join is known, the ring is left alone from now on
    uint32_t from, to;         // iOS's first frame; the end of what was taken
    uint32_t join;             // where the sound after the jump begins; to, if there was no jump
    uint32_t calm;             // to, when stamp 3 was first seen
    uint32_t written;          // the end of everything iOS has written: it grows with each of iOS's cycles
    uint32_t frames[NATIVE_IOA2_INTAKE_FRAMES];   // by iOS's position
};

// Optional board-supplied haptic actuator sink callbacks.
// When omitted (or when start == NULL), no Actuator IOAudio2Device is published
// and NativeIOA2Audio has zero dependency on any haptics driver.
struct NativeIOA2ActuatorOps {
    void *ctx;
    // Returns 0 on success; non-zero leaves audio endpoints published without Actuator.
    int (*start)(void *ctx);
    // Called on Actuator IO start to clear any pending cancel latch. Optional.
    void (*reset_cancel)(void *ctx);
    // Receives a 7-bit envelope amplitude (0..127) per bucket. Optional.
    void (*enqueue_sample)(void *ctx, uint8_t amplitude);
    // Called on Actuator IO stop and driver withdraw. Optional.
    void (*cancel)(void *ctx);
};

// Board and platform configuration passed to native_ioa2_audio_publish*().
// Zero-initialized fields receive defaults via native_ioa2_config_init_defaults().
struct NativeIOA2Config {
    uint32_t initial_route;              // NATIVE_IOA2_ROUTE_SPEAKER / _RECEIVER
    uint32_t endpoint_mask;              // 0 -> NATIVE_IOA2_EP_ALL
    uint32_t speaker_channels;           // 0 -> 2 (stereo), max 8
    uint32_t receiver_channels;          // 0 -> 1 (mono), max 8
    uint32_t mic_channels;               // 0 -> 1 (mono), max 8

    uint32_t out_latency_frames;         // 0 -> NATIVE_IOA2_DEFAULT_OUT_LATENCY_FRAMES
    uint32_t out_safety_frames;          // 0 -> NATIVE_IOA2_DEFAULT_OUT_SAFETY_FRAMES
    uint32_t in_latency_frames;          // 0 -> NATIVE_IOA2_DEFAULT_IN_LATENCY_FRAMES
    uint32_t in_safety_frames;           // 0 -> NATIVE_IOA2_DEFAULT_IN_SAFETY_FRAMES

    // Optional 3-wrap zero-timestamp (ZTS) startup slew for non-24 MHz host timebases
    // (e.g. 19.2 MHz CNTVCT_EL0 vs CoreAudio's 24.0 MHz initial HALS_IOClock estimate).
    // Cumulative extra hardware frames after wraps 1, 2, 3 (must be non-decreasing).
    // Default 0 (disabled; exact 0-extra 1:1 wrap spacing).
    uint32_t enable_zts_slew;
    uint32_t zts_slew_cum_extra[3];
    // The Speaker's quick start instead of the curve (NativeIOA2Core.h, struct NativeIOA2Slew); 19.2 MHz only. Its ring is then filled with
    // speaker_ring_fill (a stereo frame) at each start, so its reader can tell what iOS has not written yet. Default 0.
    uint32_t speaker_quick_start;
    uint32_t speaker_ring_fill;

    // Optional Actuator endpoint (published only when enable_actuator && actuator_ops->start).
    bool enable_actuator;
    uint32_t actuator_latency_frames;    // 0 -> NATIVE_IOA2_DEFAULT_ACTUATOR_LATENCY_FRAMES
    uint32_t actuator_safety_frames;     // 0 -> NATIVE_IOA2_DEFAULT_ACTUATOR_SAFETY_FRAMES
    uint32_t actuator_bucket_frames;     // 0 -> NATIVE_IOA2_DEFAULT_ACTUATOR_BUCKET_FRAMES
    uint32_t actuator_noise_floor;       // 0 -> NATIVE_IOA2_DEFAULT_ACTUATOR_NOISE_FLOOR
    const struct NativeIOA2ActuatorOps *actuator_ops;

    // Optional IORegistry "device manufacturer" string (NULL/empty -> "Apple").
    const char *manufacturer;

    // Optional 8-element legacy telemetry array (NULL to disable):
    // [0] published (0/1), [1] startIO count, [3] setControlValue count, [5] getIOBuffer count.
    volatile int32_t *service_counters;

    // Answer VirtualAudio's 'spac' device property (HAL speaker protection active) with 1 on the Speaker. Real iPhones get it from the
    // HAL's speaker_hal graph, which needs amplifier telemetry streams. Products whose routes require it (every recent iPhone) refuse
    // the speaker without it. Set it only when the board itself limits what reaches the speakers.
    bool speaker_protection;
};

// Shared lock-free state exchanged with the board/SoC PCM backend (e.g. AudioReach/GPR).
struct NativeIOA2SharedState {
    int16_t *speaker_ring;   // NATIVE_IOA2_RING_FRAMES * speaker_channels
    int16_t *receiver_ring;  // NATIVE_IOA2_RING_FRAMES * receiver_channels
    int16_t *mic_ring;       // NATIVE_IOA2_RING_FRAMES * mic_channels
    int16_t *actuator_ring;  // NATIVE_IOA2_RING_FRAMES * 1 (NULL when Actuator disabled)

    volatile uint32_t published;
    volatile uint32_t speaker_running;
    volatile uint32_t receiver_running;
    volatile uint32_t mic_running;
    volatile uint32_t actuator_running;
    volatile uint32_t wanted_route;      // NATIVE_IOA2_ROUTE_SPEAKER / _RECEIVER
    volatile uint32_t active_route;      // Hardware-configured route (owned by PCM backend)
    volatile uint32_t output_epoch;      // Incremented on Speaker/Receiver start or route switch
    volatile uint32_t input_epoch;       // Incremented on HPMic start

    volatile uint64_t speaker_anchor_host;
    volatile uint64_t receiver_anchor_host;
    volatile uint64_t mic_anchor_host;
    volatile uint64_t actuator_anchor_host;

    volatile uint32_t speaker_volume;    // 0..100 (default 100)
    volatile uint32_t receiver_volume;   // 0..100 (default 100)

    volatile uint32_t speaker_starts;
    volatile uint32_t receiver_starts;
    volatile uint32_t mic_starts;
    volatile uint32_t actuator_starts;
    volatile uint32_t actuator_envelopes;
    volatile uint32_t actuator_peak;
    volatile uint32_t control_sets;
    volatile uint32_t control_last;      // last setControlValue: endpoint << 28 | control ID << 16 | value (clipped to 0xffff)
    struct NativeIOA2Intake *speaker_intake;   // NULL without the quick start
    volatile uint32_t speaker_volumes;   // the last four Speaker volume writes, newest in the low byte
};

// Populates *cfg with conservative board-agnostic defaults (ZTS slew and Actuator disabled).
void native_ioa2_config_init_defaults(struct NativeIOA2Config *cfg);

// Configures the 3-wrap ZTS slew curve (470 -> 440 -> 415 -> 400 ticks/frame)
// for a 19.2 MHz host counter (e.g. Qualcomm SM8550 CNTVCT_EL0).
void native_ioa2_config_set_slew_19_2mhz(struct NativeIOA2Config *cfg);

// Returns the active shared state pointer (internal state unless publish_into() was used).
struct NativeIOA2SharedState *native_ioa2_audio_state(void);

// Publishes configured IOAudio2Device endpoints using the driver's internal shared state.
// Passing cfg == NULL uses native_ioa2_config_init_defaults(). Returns 0 or errno.
int native_ioa2_audio_publish(const struct NativeIOA2Config *cfg);

// Same as native_ioa2_audio_publish(), storing shared state directly in caller-owned
// *external_state (which must outlive the driver; NULL selects internal storage).
int native_ioa2_audio_publish_into(const struct NativeIOA2Config *cfg,
                                   struct NativeIOA2SharedState *external_state);

// Marks endpoints unpublished, clears running flags, cancels Actuator and timer tick.
void native_ioa2_audio_withdraw(void);

// Advances fallback zero-timestamps and drains the optional Actuator ring.
void native_ioa2_audio_tick(void);

// Feeds hardware output DMA progress (in 48 kHz frames) for phase-locked ZTS updates.
void native_ioa2_on_output_dma(uint32_t route, uint64_t dma_frames, uint64_t now_host);

// Feeds hardware input DMA progress (in 48 kHz frames) for phase-locked ZTS updates.
void native_ioa2_on_input_dma(uint64_t dma_frames, uint64_t now_host);

// Reads CoreAudio's mClientOutputPos for the given route (0 if unpublished/absent).
uint64_t native_ioa2_client_output_pos(uint32_t route);

// Linear-in-dB volume scale in Q15 (0..32768) for 0..100 control value (-36 dB..0 dB, 0=mute).
uint32_t native_ioa2_volume_q15(uint32_t vol_0_100);

#ifdef __cplusplus
}
#endif

#endif // NATIVE_IOA2_AUDIO_H
