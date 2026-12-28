/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* SM7635 (volcano) temperature decoding and thermal limits as plain arithmetic: no register access and no kernel calls, so
 * scripts/test-amethyst-thermal.py runs exactly this code on the host. Users: AmethystThermal.cpp, CpuFreqProbe.cpp and GpuPowerProbe.cpp (through patches/gpu-board/a810-thermal-dcvs.patch).
 * The TSENS v2 decoding follows UniXNU-sheng package/ThermalProbe.h (BSD-2-Clause-Patent, 57c1065). */
#ifndef AMETHYST_THERMAL_POLICY_H
#define AMETHYST_THERMAL_POLICY_H
#include <stdint.h>

/* ---- Sensors ----
 * volcano-thermal.dtsi:8-27: tsens0 TM 0x0c228000, SROT 0x0c222000, 15 sensors; tsens1 TM 0x0c229000, SROT 0x0c223000, 14 sensors;
 * both "qcom,tsens-v2". Sn_STATUS (TM 0xa0 + 4n): bits 11:0 the temperature in tenths of a degree (signed), bit 21 valid. SROT 0x0 the
 * version (31:28 major), SROT 0x4 bit 0 the controller's enable. */
enum {
    AMT_CONTROLLERS = 2, AMT_SENSORS = 15,
    AMT_TM_STATUS = 0xa0, AMT_SROT_VERSION = 0x0, AMT_SROT_CTRL = 0x4,
    AMT_STATUS_VALID = 1u << 21,
    AMT_NONE = -2147483647 - 1
};
#define AMT_TM_BASE(c)   (0x0c228000ull + 0x1000ull * (c))
#define AMT_SROT_BASE(c) (0x0c222000ull + 0x1000ull * (c))
#define AMT_COUNT(c)     ((c) ? 14u : 15u)

/* Zones (volcano-thermal.dtsi, thermal-sensors of each zone). tsens0: 0 aoss-0, 1-2 cpuss-0/1, 3-10 cpu-1-{0..3}-{0,1}, 11-14
 * cpu-0-{0..3}-0. tsens1: 0 aoss-1, 1-3 nsp, 4-5 gpuss-0/1, 6 has no zone, 7 video, 8 ddr, 9 camera, 10-13 modem.
 * The names give four cores to cluster 1, mainline milos.dtsi calls the same sensors cpu4 to cpu7, but the vendor's cooling maps pause
 * cpu3 to cpu6 for them. So the eight are one group, and both P frequency domains follow its hottest sensor. */
enum {AMT_E, AMT_P, AMT_GPU, AMT_DDR, AMT_OTHER, AMT_GROUPS};
static inline unsigned amt_group(unsigned c, unsigned s)
{
    if (c == 0) return s >= 11 ? AMT_E : s >= 1 ? AMT_P : AMT_OTHER;   /* cpuss counts for the P cores */
    return s == 4 || s == 5 ? AMT_GPU : s == 8 ? AMT_DDR : AMT_OTHER;
}
/* Millidegrees of a status word; AMT_NONE when it is not valid or not plausible for silicon (-40 to 150 degrees). */
static inline int32_t amt_decode(uint32_t status)
{
    if (!(status & AMT_STATUS_VALID)) return AMT_NONE;
    const int32_t raw = (int32_t)(status & 0xfff), mc = (raw & 0x800 ? raw - 0x1000 : raw) * 100;
    return mc < -40000 || mc > 150000 ? AMT_NONE : mc;
}
static inline int amt_controller_usable(uint32_t version, uint32_t ctrl) {return version >> 28 == 2 && (ctrl & 1);}

/* ---- Limits: they only ever lower a maximum ----
 * GPU: the stock trip, 95 degrees with 5 of hysteresis on both gpuss zones, against msm_gpu with no lower limit (tj_cfg).
 * Losing the sensors while hot keeps the steps already taken.
 * CPU: stock pauses a core at 110 degrees (hysteresis 8 to 10) and the firmware's own limiter works below that. This port cannot pause a
 * core, so it lowers the frequency from 100 degrees; 100, 92 and 108 are this port's choice, all below the stock trip. 105 for the GPU's
 * immediate minimum is also this port's choice, under the 115 degree reset-monitor trip. */
struct amt_trip {int32_t trip, clear, hot; uint8_t most;};
static const struct amt_trip amt_trip_gpu = {95000, 90000, 105000, 8}, amt_trip_cpu = {100000, 92000, 108000, 12};
enum {AMT_MISSING_MS = 300, AMT_STALE_MS = 1000, AMT_RELEASE_MS = 500, AMT_STEP_MS = 20};
struct amt_throttle {uint32_t steps, up_ms, cool_ms, missing_ms, blind, hits;};
/* One sample. A step down (at most one per 20 ms) while at or above the trip, all of them at hot, one step back per 500 ms at or below
 * clear, no change between. Without a reading the steps stay, and after 300 ms the group counts as blind. */
static inline void amt_throttle_update(struct amt_throttle *t, const struct amt_trip *p, int32_t mc, uint32_t dt_ms)
{
    if (mc == AMT_NONE) {
        t->missing_ms = t->missing_ms + dt_ms > 100000 ? 100000 : t->missing_ms + dt_ms;
        if (t->missing_ms >= AMT_MISSING_MS) t->blind = 1;
        t->cool_ms = 0;
        return;
    }
    t->missing_ms = 0; t->blind = 0;
    if (mc >= p->trip) {
        t->cool_ms = 0;
        if (!t->steps) {++t->hits; t->up_ms = AMT_STEP_MS;} else t->up_ms += dt_ms;
        if (mc >= p->hot) t->steps = p->most;
        else if (t->up_ms >= AMT_STEP_MS) {t->up_ms = 0; if (t->steps < p->most) ++t->steps;}
    } else if (mc <= p->clear) {
        t->up_ms = 0;
        t->cool_ms += dt_ms;
        if (t->cool_ms >= AMT_RELEASE_MS) {t->cool_ms = 0; if (t->steps) --t->steps;}
    } else {
        t->up_ms = t->cool_ms = 0;
    }
}
/* The published word per group (0 E, 1 P, 2 GPU): the steps, or AMT_BLIND. A reader also treats an old word as blind. */
enum {AMT_BLIND = 0x100, AMT_OFF = 0, AMT_LOG = 1, AMT_ON = 2, AMT_UNSET = 0xff};
static inline uint32_t amt_effective(uint32_t mode, uint32_t word, uint32_t now_ms, uint32_t sample_ms)
{
    if (mode == AMT_OFF || mode == AMT_LOG) return 0;             /* switched off by the boot argument */
    if (mode != AMT_ON || (uint32_t)(now_ms - sample_ms) > AMT_STALE_MS) return word | AMT_BLIND;
    return word;
}
/* CPU: 5 % of the domain's maximum per step, 40 % at the end; 75 % when blind (the firmware's limiter still works then). */
static inline uint32_t amt_cpu_khz(uint32_t max_khz, uint32_t word)
{
    const uint32_t steps = (word & 0xff) > 12 ? 12 : word & 0xff;
    uint32_t pct = 100 - 5 * steps;
    if ((word & AMT_BLIND) && pct > 75) pct = 75;
    return (uint32_t)((uint64_t)max_khz * pct / 100);
}
/* GPU: one level per step, level 1 at the end; blind: at most 763 MHz, the ceiling the 3a's port kept while nothing measured the GPU. */
static inline unsigned amt_gpu_ceiling(const uint32_t *mhz, unsigned ceiling, uint32_t word)
{
    const unsigned steps = word & 0xff;
    unsigned limit = ceiling > steps ? ceiling - steps : 1;
    if (word & AMT_BLIND) while (limit > 1 && mhz[limit] > 763) --limit;
    return limit;
}
/* How warm the phone feels, from the battery's temperature (hundredths of a degree): the silicon trips above only protect the chip, and
 * kaud52 (2026-12-27) went from 39.5 to 44.2 degrees in 17 minutes with none of them reached. The values are this port's choice: a level up
 * at 41, 43 and 45 degrees, down again one degree lower. No plausible reading (0 to 80 degrees) keeps the level. */
static const int32_t amt_comfort_up[3] = {4100, 4300, 4500};
static inline unsigned amt_comfort_level(unsigned level, int32_t centi)
{
    if (centi <= 0 || centi > 8000) return level;
    while (level < 3 && centi >= amt_comfort_up[level]) ++level;
    while (level > 0 && centi < amt_comfort_up[level - 1] - 100) --level;
    return level;
}
/* Steps for the CPU (5 % each) and the GPU (one level each); the larger of these and the silicon's steps applies. */
static const uint8_t amt_comfort_cpu[4] = {0, 2, 5, 8}, amt_comfort_gpu[4] = {0, 1, 3, 5};
#endif
