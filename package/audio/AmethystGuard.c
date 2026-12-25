/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "AmethystGuard.h"

int guard_status(Guard *g, unsigned amp, uint16_t status, uint64_t now)
{
    if (amp >= GUARD_AMPS) return GuardKeep;
    g->unread[amp] = 0;
    const uint32_t hard = status & GUARD_FS_HARD, soft = status & GUARD_FS_SOFT;
    g->seen |= (hard | soft) << (16 * amp);
    g->hard_run[amp] = hard ? (uint8_t)(g->hard_run[amp] < 255 ? g->hard_run[amp] + 1 : 255) : 0;
    g->soft_run[amp] = soft ? (uint8_t)(g->soft_run[amp] < 255 ? g->soft_run[amp] + 1 : 255) : 0;
    if (hard || soft) g->last_fault = now;
    if (g->off) return GuardKeep;
    if (g->hard_run[amp] >= 2) {
        g->hard_run[0] = g->hard_run[1] = 0;
        g->trips++;
        g->off = 1;
        g->off_until = now + GUARD_OFF_MS;
        g->cut = g->cut + 2 * GUARD_CUT_STEP > GUARD_CUT_MAX ? GUARD_CUT_MAX : g->cut + 2 * GUARD_CUT_STEP;
        return GuardPowerOff;
    }
    if (g->soft_run[amp] >= 2) {
        g->soft_run[amp] = 0;       /* the next step needs two more reads */
        g->soft++;
        g->cut = g->cut + GUARD_CUT_STEP > GUARD_CUT_MAX ? GUARD_CUT_MAX : g->cut + GUARD_CUT_STEP;
    }
    return GuardKeep;
}

int guard_unread(Guard *g, unsigned amp, uint64_t now)
{
    if (amp >= GUARD_AMPS) return GuardKeep;
    if (g->unread[amp] < 255) g->unread[amp]++;
    if (g->off || g->unread[amp] < 2) return GuardKeep;
    g->last_fault = now;            /* no cut comes back while a part is silent */
    if (g->hard_run[amp]) {
        const uint8_t unread = g->unread[amp];
        const int r = guard_status(g, amp, GUARD_FS_HARD & (g->seen >> (16 * amp)), now);
        g->unread[amp] = unread;
        return r;
    }
    if (g->unread[amp] == 2) g->cut = g->cut + GUARD_CUT_STEP > GUARD_CUT_MAX ? GUARD_CUT_MAX : g->cut + GUARD_CUT_STEP;
    return GuardKeep;
}

void guard_tick(Guard *g, uint64_t now)
{
    for (unsigned i = 0; i < GUARD_AMPS; ++i) if (g->unread[i] >= 2) return;    /* a silent part cannot be watched: its cut stays */
    if (!g->cut || g->off || now < g->last_fault + GUARD_HOLD_MS || now < g->last_step + 1000) return;
    g->last_step = now;
    g->cut--;
}

int guard_blocked(Guard *g, uint64_t now)
{
    if (!g->off) return 0;
    if (g->trips >= GUARD_TRIPS || now < g->off_until) return 1;
    g->off = 0;
    g->last_fault = now;            /* the cut holds for its full time after the restart */
    return 0;
}

uint32_t guard_gain(uint32_t q15, uint32_t cut)
{
    static const uint16_t fine[6] = {32768, 29205, 26029, 23198, 20675, 18427};    /* 0..5 dB down */
    if (cut >= 90) return 0;
    return ((q15 >> (cut / 6)) * fine[cut % 6]) >> 15;
}

void limiter_run(Limiter *l, int16_t *stereo, uint32_t frames)
{
    if (!frames) return;
    if (!l->gain) l->gain = l->low = 32768;
    int32_t top = 0;
    for (uint32_t i = 0; i < 2 * frames; ++i) {
        const int32_t v = stereo[i] < 0 ? -(int32_t)stereo[i] : stereo[i];
        if (v > top) top = v;
    }
    uint64_t sum[2] = {0, 0};
    for (uint32_t i = 0; i < frames; ++i) {
        for (unsigned c = 0; c < 2; ++c) {
            /* y = a (y1 + x - x1), the state with 8 fraction bits */
            const int32_t x = (int32_t)stereo[2 * i + c] * 256;
            const int64_t y = ((int64_t)l->y1[c] + x - l->x1[c]) * LIMIT_HPF_Q15 / 32768;
            l->x1[c] = x;
            l->y1[c] = (int32_t)y;
            int32_t v = (int32_t)(y / 256);
            if (v > top) v = top;
            if (v < -top) v = -top;
            sum[c] += (uint64_t)((int64_t)v * v);
            stereo[2 * i + c] = (int16_t)(v * (int32_t)l->gain / 32768);
        }
    }
    uint32_t loud = 0;
    for (unsigned c = 0; c < 2; ++c) {
        const uint32_t mean = (uint32_t)(sum[c] / frames);
        l->mean[c] = mean > l->mean[c] ? l->mean[c] + ((mean - l->mean[c]) >> LIMIT_SHIFT) : l->mean[c] - ((l->mean[c] - mean) >> LIMIT_SHIFT);
        if (l->mean[c] > loud) loud = l->mean[c];
    }
    /* The gain moves by at most 1/256 per period (0.03 dB, 3 dB a second) towards the one that keeps mean * gain^2 at the limit. */
    const uint64_t power = ((uint64_t)loud * l->gain >> 15) * l->gain >> 15;
    if (power > LIMIT_MEAN) l->gain -= l->gain / 256 + 1;
    else if (l->gain < 32768 && power < LIMIT_MEAN - LIMIT_MEAN / 16) l->gain += l->gain / 256 + 1;
    if (l->gain > 32768) l->gain = 32768;
    if (l->gain < l->low) l->low = l->gain;
}
