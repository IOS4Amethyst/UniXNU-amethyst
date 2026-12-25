/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The video streams' own context bank on SM7635's apps SMMU: from marble's MarbleAppsSmmu (BSD-2-Clause-Patent). Differences here: groups and
 * banks are taken from the top (the Wi-Fi, touch, audio and storage code take theirs from the bottom), the last bank stays the shared
 * pass-through bank (SmmuBypass.h), and a group that already covers a video stream is reported, never replaced. */
#ifndef AMETHYST_VIDEO_SMMU_H
#define AMETHYST_VIDEO_SMMU_H
#include <stdbool.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
#define AMETHYST_VIDEO_SMMU_BASE 0x15000000ULL
#define AMETHYST_VIDEO_SMMU_SIZE 0x00100000ULL   /* msm-arm-smmu-volcano.dtsi; ArmSmmu4K wants all 2 * 128 pages of ID1 */
#define AMETHYST_VIDEO_SMMU_MAX_STREAMS 4u

struct amethyst_video_smmu_io {
    void *context;
    uint32_t (*read)(void *context, uint32_t offset);
    void (*write)(void *context, uint32_t offset, uint32_t value);
};

struct amethyst_video_smmu_domain {
    unsigned bank, asid, pages, count;
    unsigned slots[AMETHYST_VIDEO_SMMU_MAX_STREAMS];
    uint16_t sids[AMETHYST_VIDEO_SMMU_MAX_STREAMS];
    uint16_t masks[AMETHYST_VIDEO_SMMU_MAX_STREAMS];
    bool routed;
    uint32_t id0, id1, id2;
    unsigned free_slots, unused_banks, exhausted;
    uint32_t scr0, busy_slot, busy_smr, busy_s2cr;   /* -EBUSY: the group that has the stream */
};

int amethyst_video_smmu_pick(const struct amethyst_video_smmu_io *, const uint16_t *sids, const uint16_t *masks, unsigned count,
                          struct amethyst_video_smmu_domain *);
int amethyst_video_smmu_route(const struct amethyst_video_smmu_io *, struct amethyst_video_smmu_domain *);
void amethyst_video_smmu_unroute(const struct amethyst_video_smmu_io *, struct amethyst_video_smmu_domain *);
#ifdef __cplusplus
}
#endif
#endif
