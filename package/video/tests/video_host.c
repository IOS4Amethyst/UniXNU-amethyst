/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The step order (AmethystVideoStage.c) and the stream/bank choice (AmethystVideoSmmu.c) against a fake SMMU. */
#include "AmethystVideoStage.h"
#include "AmethystVideoSmmu.h"
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>

static unsigned ran[32], undone[32], runs, undos, fail_at;
static int run(void *c, unsigned s) {(void)c; ran[runs++] = s; return s == fail_at ? -5 : 0;}
static void undo(void *c, unsigned s) {(void)c; undone[undos++] = s;}
static struct amethyst_video_result go(uint32_t limit, unsigned fail)
{
    const struct amethyst_video_steps steps = {NULL, run, undo};
    runs = undos = 0; fail_at = fail;
    return amethyst_video_run(&steps, limit);
}
static void stages(void)
{
    struct amethyst_video_result r = go(0, 0);
    assert(!runs && !undos && !r.passed);
    r = go(9, 0); assert(!runs && !r.limit);                /* not a step: off */
    r = go(0xffffffffu, 0); assert(!runs);
    for (unsigned limit = 1; limit <= 8; ++limit) {
        r = go(limit, 0);
        assert(r.passed == limit && !r.failed && runs == limit);
        for (unsigned i = 0; i < runs; ++i) assert(ran[i] == i + 1);
        if (limit == 8) assert(!undos && !r.undone);        /* only the service stays */
        else {assert(undos == limit); for (unsigned i = 0; i < undos; ++i) assert(undone[i] == limit - i);}
        for (unsigned f = 1; f <= limit; ++f) {
            r = go(limit, f);
            assert(r.failed == f && r.error == -5 && r.passed == f - 1 && runs == f && undos == f - 1);   /* not the failed one */
        }
    }
    puts("stage: limits, order and undo ok");
}

/* 128 groups, 78 banks at page 64: ID1 as (NUMPAGENDXB 5). The registers are words; writes are recorded. */
static uint32_t regs[AMETHYST_VIDEO_SMMU_SIZE / 4];
static unsigned writes, stuck;
static uint32_t rd(void *c, uint32_t o) {(void)c; assert(!(o & 3) && o < sizeof regs); return regs[o / 4];}
static void wr(void *c, uint32_t o, uint32_t v) {(void)c; assert(!(o & 3) && o < sizeof regs); ++writes; if (o != stuck) regs[o / 4] = v;}
static const struct amethyst_video_smmu_io io = {NULL, rd, wr};
static const uint16_t sids[2] = {0x1960, 0x1967}, masks[2] = {0, 0};
enum {BANKS = 78, PAGES = 64};
static void reset(void)
{
    memset(regs, 0, sizeof regs);
    regs[0x20 / 4] = 1u << 30 | 1u << 27 | 128; regs[0x24 / 4] = 5u << 28 | BANKS; regs[0x28 / 4] = 1u << 12 | 2u << 4;
    regs[0] = 0x200000;
    writes = 0; stuck = ~0u;
    /* the first five groups belong to others, on banks 0-4 */
    for (unsigned i = 0; i < 5; ++i) {regs[0x800 / 4 + i] = 1u << 31 | (0x400 + i); regs[0xc00 / 4 + i] = i; regs[(PAGES + i) * 1024] = 1; regs[(PAGES + i) * 1024 + 9] = (i + 1) << 16;}
}
static void smmu(void)
{
    struct amethyst_video_smmu_domain d;
    reset();
    static uint32_t before[AMETHYST_VIDEO_SMMU_SIZE / 4];
    memcpy(before, regs, sizeof regs);
    assert(!amethyst_video_smmu_pick(&io, sids, masks, 2, &d) && !writes);           /* the choice only reads */
    assert(d.slots[0] == 127 && d.slots[1] == 126 && d.bank == BANKS - 2 && d.asid == 6);
    assert(!amethyst_video_smmu_route(&io, &d) && d.routed);
    assert(regs[0x800 / 4 + 127] == (1u << 31 | 0x1960) && regs[0x800 / 4 + 126] == (1u << 31 | 0x1967) && regs[0xc00 / 4 + 127] == d.bank);
    amethyst_video_smmu_unroute(&io, &d);
    assert(!regs[0x800 / 4 + 127] && !regs[0x800 / 4 + 126] && regs[0xc00 / 4 + 127] == 2u << 16);
    for (unsigned i = 0; i < 5; ++i) assert(regs[0x800 / 4 + i] == before[0x800 / 4 + i] && regs[0xc00 / 4 + i] == before[0xc00 / 4 + i]);

    /* a group of someone else's covers a video stream, also through its mask: reported, nothing written */
    for (unsigned m = 0; m < 2; ++m) {
        reset();
        regs[0x800 / 4 + 9] = 1u << 31 | (m ? 0xfu << 16 | 0x1960 : 0x1967); regs[0xc00 / 4 + 9] = 7;
        assert(amethyst_video_smmu_pick(&io, sids, masks, 2, &d) == -EBUSY && d.busy_slot == 9 && d.busy_s2cr == 7 && !writes);
    }
    /* the phone's own ID registers (video1, 2026-12-26): 128 pages, 72 banks; ArmSmmu4KProgram refuses a window below twice the pages */
    memset(regs, 0, sizeof regs); writes = 0;
    regs[0] = 0x280406; regs[0x20 / 4] = 0x4c017e72; regs[0x24 / 4] = 0x60000048; regs[0x28 / 4] = 0x5111;
    assert(!amethyst_video_smmu_pick(&io, sids, masks, 2, &d) && d.pages == 128 && d.bank == 70 && d.asid == 1 && !writes);
    assert(AMETHYST_VIDEO_SMMU_SIZE >= 2u * d.pages * 4096u);

    reset(); regs[0] |= 1; assert(amethyst_video_smmu_pick(&io, sids, masks, 2, &d) == -ENOTSUP);
    reset(); regs[0x24 / 4] = 0xffffffff; assert(amethyst_video_smmu_pick(&io, sids, masks, 2, &d) == -ENOTSUP);   /* a hidden SMMU */
    reset(); memset(&regs[0x20 / 4], 0, 12); assert(amethyst_video_smmu_pick(&io, sids, masks, 2, &d) == -ENOTSUP);
    reset(); for (unsigned i = 0; i < 128; ++i) if (i != 60) regs[0x800 / 4 + i] = 1u << 31 | i;
    assert(amethyst_video_smmu_pick(&io, sids, masks, 2, &d) == -ENOSPC && d.exhausted == 1 && !writes);
    reset(); for (unsigned i = 0; i < BANKS; ++i) regs[(PAGES + i) * 1024] = 1;
    assert(amethyst_video_smmu_pick(&io, sids, masks, 2, &d) == -ENOSPC && d.exhausted == 2 && !writes);
    /* taken between the pick and the route: the other's group is left alone, ours is given back */
    reset(); assert(!amethyst_video_smmu_pick(&io, sids, masks, 2, &d));
    regs[0x800 / 4 + 126] = 1u << 31 | 0x77; regs[0xc00 / 4 + 126] = 3;
    assert(amethyst_video_smmu_route(&io, &d) == -EAGAIN && regs[0x800 / 4 + 126] == (1u << 31 | 0x77) && regs[0xc00 / 4 + 126] == 3 && !regs[0x800 / 4 + 127]);
    /* the hypervisor ignores a write: an error, and nothing stays routed */
    reset(); assert(!amethyst_video_smmu_pick(&io, sids, masks, 2, &d)); stuck = 0x800 + 126 * 4;
    assert(amethyst_video_smmu_route(&io, &d) == -EIO && !d.routed && !regs[0x800 / 4 + 127]);
    puts("smmu: pick, route, unroute, busy, hidden, full, raced and ignored writes ok");
}
int main(void) {stages(); smmu(); return 0;}
