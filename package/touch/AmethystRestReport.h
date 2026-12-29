/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* How often and how long another processor slept: its own counters in shared memory. Layout and items as Linux drivers/soc/qcom/
 * subsystem_sleep_stats.c (struct sleep_stats). The times are the 19.2 MHz counter, the one mach_absolute_time reads here. Reads only. */
#ifndef AMETHYST_REST_REPORT_H
#define AMETHYST_REST_REPORT_H
#include <stdint.h>
#include "../wifi/QcomSmem.h"
struct amethyst_subsystem_sleep {uint32_t count, seconds, asleep;};
static inline int amethyst_subsystem_sleep_read(const QcomSmem *smem, uint16_t host, uint16_t item, uint64_t now, struct amethyst_subsystem_sleep *out)
{
    QcomSmemPartition part;
    uint32_t at, size, w[8];
    if (qcom_smem_partition(smem, QCOM_SMEM_HOST_APPS, host, &part) || qcom_smem_find(smem, &part, item, &at, &size) || size < sizeof w) return 0;
    for (unsigned i = 0; i < 8; ++i) w[i] = qcom_smem_read32(smem, at + i * 4);
    const uint64_t entered = w[2] | (uint64_t)w[3] << 32, left = w[4] | (uint64_t)w[5] << 32;
    uint64_t total = w[6] | (uint64_t)w[7] << 32;
    out->count = w[1];
    out->asleep = entered > left;
    if (out->asleep && now > entered) total += now - entered;
    out->seconds = (uint32_t)(total / 19200000u);
    return 1;
}
#endif
