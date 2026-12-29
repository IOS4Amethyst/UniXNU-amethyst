// SPDX-License-Identifier: BSD-2-Clause-Patent
// Pure-C, zero-XNU-header helpers shared by NativeIOA2Audio.cpp and host unit tests.
#ifndef NATIVE_IOA2_CORE_H
#define NATIVE_IOA2_CORE_H

#include "NativeIOA2Audio.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct NativeIOA2Timebase {
    uint64_t ticks_num;
    uint64_t ticks_den;
};

struct NativeIOA2Slew {
    uint32_t enabled;
    uint32_t cum_extra[3];
    // The quick start, instead of the curve. iOS's HAL (24A446, HALS_IOClock::Update) takes 24 MHz for the host clock until it has stamps, uses
    // the mean of the last 12 intervals between them and counts that first guess (500 ticks a frame) as one of them. So the first real interval
    // is a quarter short (300 ticks a frame at 19.2 MHz): the mean is right from the second stamp on. Stamp 0 lies in the past, and stamps 1
    // and 2 are shown one at a time, NATIVE_IOA2_QUICK_STEP frames apart: the HAL must see every one.
    uint32_t quick;
};

struct NativeIOA2ClockState {
    uint64_t anchor_host;
    uint64_t wrap_count;
    uint64_t last_status_host;
    uint64_t prev_dma_frames;
    uint64_t prev_dma_host;
    uint64_t last_dma_host;
    bool dma_active;
};

struct NativeIOA2ActuatorState {
    uint64_t read_pos;
    uint32_t bucket_frames;
    uint32_t bucket_peak;
    bool trailing;
};

// Normalizes and validates caller config into *out. Returns false on invalid parameters.
bool native_ioa2_config_normalize(const struct NativeIOA2Config *in,
                                  struct NativeIOA2Config *out);

// Computes GCD-reduced ticks/frame rational ratio from mach_timebase_info numer/denom.
bool native_ioa2_timebase_init(uint32_t rate_hz, uint32_t tb_numer, uint32_t tb_denom,
                               struct NativeIOA2Timebase *out);

uint64_t native_ioa2_ticks_to_frames(uint64_t ticks, const struct NativeIOA2Timebase *tb);
uint64_t native_ioa2_frames_to_ticks(uint64_t frames, const struct NativeIOA2Timebase *tb);

uint64_t native_ioa2_slew_target_hw_frames(uint64_t wrap, const struct NativeIOA2Slew *slew);
uint64_t native_ioa2_slew_hw_to_sample_frames(uint64_t hw_frames,
                                               const struct NativeIOA2Slew *slew);

void native_ioa2_clock_reset(struct NativeIOA2ClockState *st, uint64_t now_host);
// The quick start's stamps 1 and 2 (slew->quick); true when one should be published. Call it before clock_on_dma and clock_tick, which leave
// these two alone. anchor_host is the time of stamp 0, NATIVE_IOA2_QUICK_PAST frames before the start.
bool native_ioa2_clock_quick(struct NativeIOA2ClockState *st, const struct NativeIOA2Timebase *tb,
                             const struct NativeIOA2Slew *slew, uint64_t now_host,
                             uint64_t *out_sample_time, uint64_t *out_host_time);

// Returns true when a new zero-timestamp should be published to IOAudio2EngineStatus.
bool native_ioa2_clock_on_dma(struct NativeIOA2ClockState *st,
                              const struct NativeIOA2Slew *slew,
                              uint64_t dma_frames, uint64_t now_host,
                              uint64_t *out_sample_time, uint64_t *out_host_time);

// Returns true when the fallback (non-DMA / idle DMA) timer crosses a wrap boundary.
bool native_ioa2_clock_tick(struct NativeIOA2ClockState *st,
                            const struct NativeIOA2Timebase *tb,
                            const struct NativeIOA2Slew *slew,
                            uint64_t now_host,
                            uint64_t *out_sample_time, uint64_t *out_host_time);

void native_ioa2_actuator_reset(struct NativeIOA2ActuatorState *st);

// Drains mono int16 samples from ring[0..ring_frames-1] up to target_pos, clearing
// consumed slots and extracting 7-bit peak envelopes (0..127) per bucket.
// Returns the number of bytes written to emit_buf (<= emit_cap).
uint32_t native_ioa2_actuator_consume(struct NativeIOA2ActuatorState *st,
                                      int16_t *ring, uint32_t ring_frames,
                                      uint64_t target_pos,
                                      uint32_t bucket_len, uint32_t noise_floor,
                                      uint8_t *emit_buf, uint32_t emit_cap,
                                      uint32_t *out_envelopes,
                                      uint32_t *out_max_peak);

#ifdef __cplusplus
}
#endif

#endif // NATIVE_IOA2_CORE_H
