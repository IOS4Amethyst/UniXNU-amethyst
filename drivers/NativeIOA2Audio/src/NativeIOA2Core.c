// SPDX-License-Identifier: BSD-2-Clause-Patent
// Pure-C, integer-only (GPR-only, zero XNU headers) core math and state machines
// for NativeIOA2Audio. Compiled into both the kernel driver and host unit tests.

#include "NativeIOA2Core.h"

enum {
    kNativeIOA2MaxChannels = 8u,
    kNativeIOA2MaxNoiseFloor = 32767u,
    kNativeIOA2MaxSlewExtra = NATIVE_IOA2_RING_FRAMES * 4u,
};

// Exact linear-in-dB 10^((-36 + 0.36 * v) / 20) * 32768 for v = 0..100 (0 = mute, 100 = 32768).
static const uint16_t kLinearDbQ15[101] = {
       0,   541,   564,   588,   613,   639,   666,   694,   724,   754,
     786,   819,   854,   890,   928,   967,  1008,  1051,  1095,  1141,
    1190,  1240,  1293,  1347,  1404,  1464,  1526,  1590,  1657,  1728,
    1801,  1877,  1956,  2039,  2125,  2215,  2309,  2407,  2509,  2615,
    2726,  2841,  2961,  3086,  3217,  3353,  3495,  3643,  3797,  3958,
    4125,  4300,  4482,  4671,  4869,  5075,  5290,  5514,  5747,  5990,
    6244,  6508,  6783,  7070,  7370,  7682,  8007,  8345,  8699,  9067,
    9450,  9850, 10267, 10702, 11154, 11627, 12119, 12631, 13166, 13723,
   14304, 14909, 15540, 16198, 16883, 17597, 18342, 19118, 19927, 20771,
   21650, 22566, 23521, 24516, 25553, 26635, 27762, 28937, 30161, 31438,
   32768
};

uint32_t native_ioa2_volume_q15(uint32_t vol_0_100) {
    if (vol_0_100 >= 100u) return 32768u;
    return kLinearDbQ15[vol_0_100];
}

void native_ioa2_config_init_defaults(struct NativeIOA2Config *cfg) {
    if (!cfg) return;
    struct NativeIOA2Config def = {
        .initial_route = NATIVE_IOA2_ROUTE_SPEAKER,
        .endpoint_mask = NATIVE_IOA2_EP_ALL,
        .speaker_channels = 2u,
        .receiver_channels = 1u,
        .mic_channels = 1u,
        .out_latency_frames = NATIVE_IOA2_DEFAULT_OUT_LATENCY_FRAMES,
        .out_safety_frames = NATIVE_IOA2_DEFAULT_OUT_SAFETY_FRAMES,
        .in_latency_frames = NATIVE_IOA2_DEFAULT_IN_LATENCY_FRAMES,
        .in_safety_frames = NATIVE_IOA2_DEFAULT_IN_SAFETY_FRAMES,
        .enable_zts_slew = 0u,
        .zts_slew_cum_extra = { 0u, 0u, 0u },
        .enable_actuator = false,
        .actuator_latency_frames = NATIVE_IOA2_DEFAULT_ACTUATOR_LATENCY_FRAMES,
        .actuator_safety_frames = NATIVE_IOA2_DEFAULT_ACTUATOR_SAFETY_FRAMES,
        .actuator_bucket_frames = NATIVE_IOA2_DEFAULT_ACTUATOR_BUCKET_FRAMES,
        .actuator_noise_floor = NATIVE_IOA2_DEFAULT_ACTUATOR_NOISE_FLOOR,
        .actuator_ops = NULL,
        .manufacturer = "Apple",
        .service_counters = NULL,
    };
    *cfg = def;
}

void native_ioa2_config_set_slew_19_2mhz(struct NativeIOA2Config *cfg) {
    if (!cfg) return;
    // Per 4096 frames: +716 (470 tpf), +410 (440 tpf), +154 (415 tpf), then exact 400 tpf @ 48 kHz / 19.2 MHz. A longer ring keeps
    // the same ticks per frame.
    const uint32_t scale = NATIVE_IOA2_RING_FRAMES / 4096u;
    cfg->enable_zts_slew = 1u;
    cfg->zts_slew_cum_extra[0] = 716u * scale;
    cfg->zts_slew_cum_extra[1] = 1126u * scale;
    cfg->zts_slew_cum_extra[2] = 1280u * scale;
}

bool native_ioa2_config_normalize(const struct NativeIOA2Config *in,
                                  struct NativeIOA2Config *out) {
    if (!out) return false;
    native_ioa2_config_init_defaults(out);
    if (!in) return true;

    if (in->endpoint_mask != 0u) {
        out->endpoint_mask = in->endpoint_mask & NATIVE_IOA2_EP_ALL;
        if (out->endpoint_mask == 0u) return false;
    }

    if (in->speaker_channels != 0u) {
        if (in->speaker_channels > kNativeIOA2MaxChannels) return false;
        out->speaker_channels = in->speaker_channels;
    }
    if (in->receiver_channels != 0u) {
        if (in->receiver_channels > kNativeIOA2MaxChannels) return false;
        out->receiver_channels = in->receiver_channels;
    }
    if (in->mic_channels != 0u) {
        if (in->mic_channels > kNativeIOA2MaxChannels) return false;
        out->mic_channels = in->mic_channels;
    }

    if (in->out_latency_frames != 0u) out->out_latency_frames = in->out_latency_frames;
    if (in->out_safety_frames != 0u) out->out_safety_frames = in->out_safety_frames;
    if (in->in_latency_frames != 0u) out->in_latency_frames = in->in_latency_frames;
    if (in->in_safety_frames != 0u) out->in_safety_frames = in->in_safety_frames;

    if (in->enable_zts_slew != 0u) {
        const uint32_t e0 = in->zts_slew_cum_extra[0];
        const uint32_t e1 = in->zts_slew_cum_extra[1];
        const uint32_t e2 = in->zts_slew_cum_extra[2];
        if (e0 > e1 || e1 > e2 || e2 > kNativeIOA2MaxSlewExtra) return false;
        out->enable_zts_slew = 1u;
        out->zts_slew_cum_extra[0] = e0;
        out->zts_slew_cum_extra[1] = e1;
        out->zts_slew_cum_extra[2] = e2;
    }

    out->speaker_quick_start = in->speaker_quick_start != 0u && out->enable_zts_slew != 0u ? 1u : 0u;
    out->speaker_ring_fill = in->speaker_ring_fill;
    out->speaker_protection = in->speaker_protection;
    if (in->actuator_latency_frames != 0u) out->actuator_latency_frames = in->actuator_latency_frames;
    if (in->actuator_safety_frames != 0u) out->actuator_safety_frames = in->actuator_safety_frames;
    if (in->actuator_bucket_frames != 0u) out->actuator_bucket_frames = in->actuator_bucket_frames;
    if (in->actuator_noise_floor != 0u) {
        if (in->actuator_noise_floor > kNativeIOA2MaxNoiseFloor) return false;
        out->actuator_noise_floor = in->actuator_noise_floor;
    }

    if (in->enable_actuator && in->actuator_ops && in->actuator_ops->start) {
        out->enable_actuator = true;
        out->actuator_ops = in->actuator_ops;
    } else {
        out->enable_actuator = false;
        out->actuator_ops = NULL;
    }

    if (in->manufacturer && in->manufacturer[0] != '\0') {
        out->manufacturer = in->manufacturer;
    }
    out->service_counters = in->service_counters;

    if (in->initial_route == NATIVE_IOA2_ROUTE_RECEIVER &&
        (out->endpoint_mask & NATIVE_IOA2_EP_RECEIVER) != 0u) {
        out->initial_route = NATIVE_IOA2_ROUTE_RECEIVER;
    } else if (in->initial_route == NATIVE_IOA2_ROUTE_SPEAKER &&
               (out->endpoint_mask & NATIVE_IOA2_EP_SPEAKER) != 0u) {
        out->initial_route = NATIVE_IOA2_ROUTE_SPEAKER;
    } else if ((out->endpoint_mask & NATIVE_IOA2_EP_SPEAKER) != 0u) {
        out->initial_route = NATIVE_IOA2_ROUTE_SPEAKER;
    } else if ((out->endpoint_mask & NATIVE_IOA2_EP_RECEIVER) != 0u) {
        out->initial_route = NATIVE_IOA2_ROUTE_RECEIVER;
    } else {
        out->initial_route = NATIVE_IOA2_ROUTE_NONE;
    }

    return true;
}

static uint64_t gcd64(uint64_t a, uint64_t b) {
    while (b != 0u) {
        const uint64_t t = a % b;
        a = b;
        b = t;
    }
    return a ? a : 1u;
}

bool native_ioa2_timebase_init(uint32_t rate_hz, uint32_t tb_numer, uint32_t tb_denom,
                               struct NativeIOA2Timebase *out) {
    if (!rate_hz || !tb_numer || !tb_denom || !out) return false;
    const uint64_t num = UINT64_C(1000000000) * (uint64_t)tb_denom;
    const uint64_t den = (uint64_t)rate_hz * (uint64_t)tb_numer;
    const uint64_t g = gcd64(num, den);
    out->ticks_num = num / g;
    out->ticks_den = den / g;
    return out->ticks_num != 0u && out->ticks_den != 0u;
}

// Overflow-safe (a * b) / c without 128-bit division helpers (__udivti3 is absent in XNU).
static uint64_t muldiv64_floor(uint64_t a, uint64_t b, uint64_t c) {
    if (c == 0u || a == 0u || b == 0u) return 0u;
    const uint64_t q = a / c;
    const uint64_t r = a % c;
    uint64_t rem_q = 0u;
    if (r <= UINT64_MAX / b) {
        rem_q = (r * b) / c;
    } else {
        // Long multiplication mod c (only reached for extreme unreduced ratios).
        uint64_t acc = 0u;
        uint64_t cur = r % c;
        uint64_t mult = b;
        while (mult != 0u) {
            if ((mult & 1u) != 0u) {
                if (acc >= c - cur) {
                    acc -= (c - cur);
                    ++rem_q;
                } else {
                    acc += cur;
                }
            }
            mult >>= 1u;
            if (mult != 0u) {
                if (cur >= c - cur) {
                    cur -= (c - cur);
                    rem_q += mult;
                } else {
                    cur <<= 1u;
                }
            }
        }
    }
    return q * b + rem_q;
}

uint64_t native_ioa2_ticks_to_frames(uint64_t ticks, const struct NativeIOA2Timebase *tb) {
    if (!tb || !tb->ticks_num || !tb->ticks_den) return 0u;
    return muldiv64_floor(ticks, tb->ticks_den, tb->ticks_num);
}

uint64_t native_ioa2_frames_to_ticks(uint64_t frames, const struct NativeIOA2Timebase *tb) {
    if (!tb || !tb->ticks_num || !tb->ticks_den) return 0u;
    return muldiv64_floor(frames, tb->ticks_num, tb->ticks_den);
}

// How early the quick start's stamps are, in frames. Found by a search over the HAL's rule (scripts/test-audio-start.py has it): iOS's clock
// stays near the real one, its steps after the first stay under 250 frames, and no interval is refused.
static const uint16_t kQuickEarly[NATIVE_IOA2_QUICK_STAMPS] = {
    1537, 1509, 1456, 1347, 1270, 1201, 1142, 1091, 1049, 1013, 984, 807, 790, 772, 572, 412, 410, 334, 333, NATIVE_IOA2_QUICK_REST
};

uint64_t native_ioa2_slew_target_hw_frames(uint64_t wrap, const struct NativeIOA2Slew *slew) {
    const uint64_t base = wrap * (uint64_t)NATIVE_IOA2_RING_FRAMES;
    if (slew && slew->quick && wrap != 0u) return base - (wrap < NATIVE_IOA2_QUICK_STAMPS ? kQuickEarly[wrap - 1u] : NATIVE_IOA2_QUICK_REST);
    if (!slew || !slew->enabled || wrap == 0u) return base;
    const uint64_t extra = (wrap <= 3u) ? slew->cum_extra[wrap - 1u] : slew->cum_extra[2];
    return base + extra;
}

uint64_t native_ioa2_slew_hw_to_sample_frames(uint64_t hw_frames,
                                               const struct NativeIOA2Slew *slew) {
    if (!slew || !slew->enabled) return hw_frames;
    const uint64_t ring = (uint64_t)NATIVE_IOA2_RING_FRAMES;
    const uint64_t w1 = ring + slew->cum_extra[0];
    const uint64_t w2 = 2u * ring + slew->cum_extra[1];
    const uint64_t w3 = 3u * ring + slew->cum_extra[2];
    if (w1 == 0u || w2 <= w1 || w3 <= w2) return hw_frames;
    if (hw_frames < w1) {
        return (hw_frames * ring) / w1;
    }
    if (hw_frames < w2) {
        return ring + ((hw_frames - w1) * ring) / (w2 - w1);
    }
    if (hw_frames < w3) {
        return 2u * ring + ((hw_frames - w2) * ring) / (w3 - w2);
    }
    return hw_frames - slew->cum_extra[2];
}

void native_ioa2_clock_reset(struct NativeIOA2ClockState *st, uint64_t now_host) {
    if (!st) return;
    st->anchor_host = now_host;
    st->wrap_count = 0u;
    st->last_status_host = now_host;
    st->prev_dma_frames = 0u;
    st->prev_dma_host = now_host;
    st->last_dma_host = 0u;
    st->dma_active = false;
    st->shown_written = 0u;
    st->block = 0u;
    st->min_step = 0u;
}

void native_ioa2_intake_reset(struct NativeIOA2Intake *in) {
    if (!in) return;
    __atomic_store_n(&in->done, 0u, __ATOMIC_RELEASE);
    in->from = in->to = in->join = in->calm = in->written = 0u;
}

void native_ioa2_intake_run(struct NativeIOA2Intake *in, uint32_t *ring, uint32_t fill, uint64_t stamps) {
    const uint32_t mask = NATIVE_IOA2_RING_FRAMES - 1u;
    if (!in || !ring) return;
    if (!in->done) {
        if (in->to == 0u) {
            uint32_t at = 0u;
            while (at < NATIVE_IOA2_RING_FRAMES && __atomic_load_n(&ring[at], __ATOMIC_RELAXED) == fill) ++at;
            if (at == NATIVE_IOA2_RING_FRAMES) return;   // nothing yet
            in->from = in->to = at;
        }
        uint32_t to = in->to;
        for (; to < NATIVE_IOA2_INTAKE_FRAMES; ++to) {
            const uint32_t v = __atomic_load_n(&ring[to & mask], __ATOMIC_RELAXED);
            if (v == fill) break;
            in->frames[to] = v;
            ring[to & mask] = fill;
        }
        in->to = to;
        in->written = to;
        uint32_t skip = 0u;
        if (to < NATIVE_IOA2_INTAKE_FRAMES && stamps >= 2u) {   // no jump before stamp 2
            for (skip = 1u; skip < NATIVE_IOA2_RING_FRAMES && __atomic_load_n(&ring[(to + skip) & mask], __ATOMIC_RELAXED) == fill;) ++skip;
            if (skip == NATIVE_IOA2_RING_FRAMES) skip = 0u;
        }
        // No jump: after stamp 3, so with its clock right, iOS went on where it was.
        if (stamps >= 3u && in->calm == 0u) in->calm = to;
        if (!skip && (in->calm == 0u || to == in->calm) && to < NATIVE_IOA2_INTAKE_FRAMES) return;
        in->join = in->written = to + skip;
        __atomic_store_n(&in->done, 1u, __ATOMIC_RELEASE);
    }
    if (stamps >= 3u) return;   // the count is only for the first three stamps
    for (uint32_t n = 0u; n < NATIVE_IOA2_RING_FRAMES && __atomic_load_n(&ring[in->written & mask], __ATOMIC_RELAXED) != fill; ++n) ++in->written;
}

bool native_ioa2_clock_quick(struct NativeIOA2ClockState *st, const struct NativeIOA2Timebase *tb,
                             const struct NativeIOA2Slew *slew, uint64_t now_host, uint32_t written,
                             uint64_t *out_sample_time, uint64_t *out_host_time) {
    if (!st || !tb || !slew || !slew->quick || !out_sample_time || !out_host_time) return false;
    if (st->wrap_count >= NATIVE_IOA2_QUICK_STAMPS || now_host <= st->anchor_host) return false;
    const uint64_t wrap = st->wrap_count + 1u;
    const uint64_t host = st->anchor_host + native_ioa2_frames_to_ticks(native_ioa2_slew_target_hw_frames(wrap, slew), tb);
    if (wrap <= 3u) {
        // Ahead of their own time, which iOS takes up to the fourth stamp. Its first block shows that it has seen stamp 0. A small block can be
        // from a cycle that had looked before the last stamp came: then it takes two.
        const uint32_t more = written - st->shown_written;
        const bool seen = wrap == 1u ? written != 0u : more != 0u && (st->block >= 768u || more > st->block);
        if (!seen && now_host - st->prev_dma_host < native_ioa2_frames_to_ticks(NATIVE_IOA2_QUICK_WAIT, tb)) return false;
        if (wrap == 1u) st->block = written;
    } else if (now_host < host) {
        return false;
    }
    st->shown_written = written;
    st->wrap_count = wrap;
    st->prev_dma_host = now_host;
    st->last_status_host = host;
    st->min_step = native_ioa2_frames_to_ticks(NATIVE_IOA2_RING_FRAMES - 48u, tb);   // 1 ms short
    *out_sample_time = wrap * (uint64_t)NATIVE_IOA2_RING_FRAMES;
    *out_host_time = host;
    return true;
}

bool native_ioa2_clock_on_dma(struct NativeIOA2ClockState *st,
                              const struct NativeIOA2Slew *slew,
                              uint64_t dma_frames, uint64_t now_host,
                              uint64_t *out_sample_time, uint64_t *out_host_time) {
    if (!st || !now_host || !out_sample_time || !out_host_time) return false;
    if (now_host < st->anchor_host) return false;
    if (slew && slew->quick && st->wrap_count < NATIVE_IOA2_QUICK_STAMPS) return false;
    if (!st->dma_active || dma_frames < st->prev_dma_frames || now_host < st->prev_dma_host) {
        st->prev_dma_frames = dma_frames;
        st->prev_dma_host = now_host;
        st->last_dma_host = now_host;
        st->dma_active = true;
        return false;
    }

    bool emitted = false;
    const uint64_t max_wraps = (UINT64_MAX / NATIVE_IOA2_RING_FRAMES) - 4u;
    const uint64_t next_wrap = st->wrap_count + 1u;
    if (st->wrap_count < max_wraps &&
        dma_frames >= native_ioa2_slew_target_hw_frames(next_wrap, slew) &&
        dma_frames > st->prev_dma_frames) {
        uint64_t wraps = next_wrap;
        while (wraps < max_wraps &&
               dma_frames >= native_ioa2_slew_target_hw_frames(wraps + 1u, slew)) {
            ++wraps;
        }
        const uint64_t target_hw = native_ioa2_slew_target_hw_frames(wraps, slew);
        const uint64_t target_sample = wraps * (uint64_t)NATIVE_IOA2_RING_FRAMES;
        uint64_t wrap_host = now_host;
        if (target_hw > st->prev_dma_frames && target_hw <= dma_frames &&
            now_host >= st->prev_dma_host) {
            const uint64_t df = dma_frames - st->prev_dma_frames;
            const uint64_t dt = now_host - st->prev_dma_host;
            const uint64_t step = target_hw - st->prev_dma_frames;
            wrap_host = st->prev_dma_host + muldiv64_floor(dt, step, df);
        }
        if (wrap_host > now_host) wrap_host = now_host;
        if (wrap_host <= st->last_status_host) {
            wrap_host = st->last_status_host + 1u;
        }
        if (st->min_step && wraps == next_wrap && wrap_host - st->last_status_host < st->min_step) wrap_host = st->last_status_host + st->min_step;
        st->wrap_count = wraps;
        st->last_status_host = wrap_host;
        *out_sample_time = target_sample;
        *out_host_time = wrap_host;
        emitted = true;
    }

    st->prev_dma_frames = dma_frames;
    st->prev_dma_host = now_host;
    st->last_dma_host = now_host;
    return emitted;
}

bool native_ioa2_clock_tick(struct NativeIOA2ClockState *st,
                            const struct NativeIOA2Timebase *tb,
                            const struct NativeIOA2Slew *slew,
                            uint64_t now_host,
                            uint64_t *out_sample_time, uint64_t *out_host_time) {
    if (!st || !tb || !out_sample_time || !out_host_time) return false;
    const uint64_t dma_idle_ticks = native_ioa2_frames_to_ticks(NATIVE_IOA2_RATE / 4u, tb); // 250 ms
    if (st->dma_active && now_host >= st->last_dma_host &&
        (now_host - st->last_dma_host) < dma_idle_ticks) {
        return false;
    }
    if (now_host <= st->anchor_host) return false;
    if (slew && slew->quick && st->wrap_count < NATIVE_IOA2_QUICK_STAMPS) return false;

    const uint64_t elapsed_frames = native_ioa2_ticks_to_frames(now_host - st->anchor_host, tb);
    const uint64_t max_wraps = (UINT64_MAX / NATIVE_IOA2_RING_FRAMES) - 4u;
    uint64_t wraps = st->wrap_count;
    while (wraps < max_wraps &&
           elapsed_frames >= native_ioa2_slew_target_hw_frames(wraps + 1u, slew)) {
        ++wraps;
    }
    if (wraps <= st->wrap_count) return false;

    st->wrap_count = wraps;
    const uint64_t sample_time = wraps * (uint64_t)NATIVE_IOA2_RING_FRAMES;
    const uint64_t hw_frames = native_ioa2_slew_target_hw_frames(wraps, slew);
    uint64_t host_time = st->anchor_host + native_ioa2_frames_to_ticks(hw_frames, tb);
    if (host_time > now_host) host_time = now_host;
    if (host_time <= st->last_status_host) host_time = st->last_status_host + 1u;
    st->last_status_host = host_time;
    *out_sample_time = sample_time;
    *out_host_time = host_time;
    return true;
}

void native_ioa2_actuator_reset(struct NativeIOA2ActuatorState *st) {
    if (!st) return;
    st->read_pos = 0u;
    st->bucket_frames = 0u;
    st->bucket_peak = 0u;
    st->trailing = false;
}

uint32_t native_ioa2_actuator_consume(struct NativeIOA2ActuatorState *st,
                                      int16_t *ring, uint32_t ring_frames,
                                      uint64_t target_pos,
                                      uint32_t bucket_len, uint32_t noise_floor,
                                      uint8_t *emit_buf, uint32_t emit_cap,
                                      uint32_t *out_envelopes,
                                      uint32_t *out_max_peak) {
    if (!st || !ring || ring_frames == 0u || (ring_frames & (ring_frames - 1u)) != 0u ||
        bucket_len == 0u) {
        return 0u;
    }
    if (target_pos <= st->read_pos) return 0u;
    if (target_pos - st->read_pos > ring_frames) {
        st->read_pos = target_pos - ring_frames;
        st->bucket_frames = 0u;
        st->bucket_peak = 0u;
    }

    uint32_t emit_count = 0u;
    uint32_t envelopes = 0u;
    uint32_t max_peak = out_max_peak ? *out_max_peak : 0u;
    const uint32_t mask = ring_frames - 1u;

    while (st->read_pos < target_pos) {
        const uint32_t slot = (uint32_t)(st->read_pos & mask);
        const int16_t sample = ring[slot];
        ring[slot] = 0;
        ++st->read_pos;

        const uint32_t mag = sample < 0
                                 ? (uint32_t)(-(int32_t)sample)
                                 : (uint32_t)sample;
        if (mag > st->bucket_peak) st->bucket_peak = mag;
        if (++st->bucket_frames >= bucket_len) {
            if (st->bucket_peak > max_peak) {
                max_peak = st->bucket_peak;
            }
            uint8_t amp = 0u;
            if (st->bucket_peak >= noise_floor) {
                amp = st->bucket_peak >= 32767u
                          ? 127u
                          : (uint8_t)((st->bucket_peak * 127u + 16384u) / 32767u);
                if (amp == 0u) amp = 1u;
            }
            if (amp > 0u) {
                if (emit_buf && emit_count < emit_cap) emit_buf[emit_count++] = amp;
                st->trailing = true;
                ++envelopes;
            } else if (st->trailing) {
                if (emit_buf && emit_count < emit_cap) emit_buf[emit_count++] = 0u;
                st->trailing = false;
            }
            st->bucket_frames = 0u;
            st->bucket_peak = 0u;
        }
    }

    if (out_envelopes) *out_envelopes = envelopes;
    if (out_max_peak) *out_max_peak = max_peak;
    return emit_count;
}
