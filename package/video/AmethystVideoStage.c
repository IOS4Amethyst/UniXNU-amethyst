/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "AmethystVideoStage.h"

struct amethyst_video_result amethyst_video_run(const struct amethyst_video_steps *s, uint32_t limit)
{
    struct amethyst_video_result r = {0, 0, 0, 0, 0};
    if (!s || !s->run || !s->undo || limit > AmethystVideoService) return r;
    r.limit = limit;
    for (unsigned stage = 1; stage <= limit; ++stage) {
        r.error = s->run(s->context, stage);
        if (r.error) {r.failed = stage; break;}
        r.passed = stage;
    }
    if (r.failed || limit < AmethystVideoService)
        for (unsigned stage = r.passed; stage; --stage) {s->undo(s->context, stage); r.undone |= 1u << stage;}
    return r;
}
