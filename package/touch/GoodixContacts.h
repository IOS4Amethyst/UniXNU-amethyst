// SPDX-License-Identifier: BSD-2-Clause-Patent
// From the detector's state (GoodixBerlinDiff.h) to the contacts iOS gets: identifiers and positions, and counts about them for the
// log. Used by AmethystTouchEvents.cpp and, unchanged, by the host checks (scripts/touch-typing-sim.c).
// Identifiers: each press gets the next of 1..ids and keeps it from down to lift (kept by the press's serial). A new press skips the
// identifiers of the fingers down now and in the last report: reusing one there would hide its lift.
#pragma once
#include "GoodixBerlinDiff.h"

struct GoodixContact { unsigned serial; int id; unsigned us; struct GoodixDiffPress down, last; int step, far; };
// Counts only: no positions, which on a keyboard would tell what was typed.
struct GoodixContactStats {
    unsigned downs;
    unsigned taps[5];       // contacts that stayed within a node of where they came down, by length: under 40, 60, 100, 200 ms, longer
    unsigned overlaps;      // contacts that came down while another was down
    unsigned jumps;         // a contact at rest that went 1.5 nodes or more from one frame to the next: two fingers taken for one
    unsigned slid;          // contacts under 250 ms that ended more than a node from where they came down: a key slid to the next, or a flick
};
struct GoodixContacts { unsigned ids, next; struct GoodixContact finger[2]; struct GoodixContactStats stats; };
struct GoodixContactReport { unsigned count; int id[2]; struct GoodixDiffPress at[2]; };

static inline void goodix_contacts_reset(struct GoodixContacts *c, unsigned ids) { memset(c, 0, sizeof *c); c->ids = ids ? ids : 1; }

static inline int goodix_contacts_far(const struct GoodixDiffPress *a, const struct GoodixDiffPress *b) {
    const int dr = (int)a->row16 - (int)b->row16, dc = (int)a->col16 - (int)b->col16;
    const int ar = dr < 0 ? -dr : dr, ac = dc < 0 ? -dc : dc;
    return ar > ac ? ar : ac;
}

// The contacts down after a goodix_diff_frame.
static inline void goodix_contacts_report(struct GoodixContacts *c, const struct GoodixDiffState *s, struct GoodixContactReport *r) {
    const struct GoodixContact last[2] = {c->finger[0], c->finger[1]};
    const unsigned serial[2] = {s->serial, s->two.serial};
    memset(r, 0, sizeof *r);
    memset(c->finger, 0, sizeof c->finger);
    r->count = !s->pressed ? 0 : s->two.down ? 2 : 1;
    for (unsigned k = 0; k < r->count; ++k) {
        struct GoodixContact *f = &c->finger[k];
        r->at[k] = k ? s->two.report : s->report;
        for (unsigned i = 0; i < 2; ++i) if (last[i].id && last[i].serial == serial[k]) *f = last[i];
        if (f->id) {
            const int step = goodix_contacts_far(&r->at[k], &f->last), far = goodix_contacts_far(&r->at[k], &f->down);
            if (step >= 24 && f->step < 8 && f->far < 16 && s->frameUs && s->frameUs <= 14000) ++c->stats.jumps;
            f->step = step; f->us += s->frameUs; f->last = r->at[k];
            if (far > f->far) f->far = far;
        } else {
            for (unsigned tries = 0; tries <= c->ids; ++tries) {
                c->next = c->next % c->ids + 1;
                if (last[0].id != (int)c->next && last[1].id != (int)c->next && c->finger[0].id != (int)c->next) break;
            }
            f->serial = serial[k]; f->id = (int)c->next; f->down = f->last = r->at[k];
            ++c->stats.downs; c->stats.overlaps += r->count == 2;
        }
        r->id[k] = f->id;
    }
    for (unsigned i = 0; i < 2; ++i) {
        const struct GoodixContact *f = &last[i];
        if (!f->id || f->id == c->finger[0].id || f->id == c->finger[1].id) continue;      // still down
        const unsigned ms = (f->us + s->frameUs) / 1000;
        if (f->far < 16) ++c->stats.taps[ms < 40 ? 0 : ms < 60 ? 1 : ms < 100 ? 2 : ms < 200 ? 3 : 4];
        else if (ms < 250 && goodix_contacts_far(&f->last, &f->down) >= 16) ++c->stats.slid;
    }
}

// Contacts that were down at any time while the screen was off (a hand picking the phone up, seen near the top edge in kaud128) stay
// hidden from iOS until they lift: one held on after the unlock and iOS took no touches for 10 s. Fingers that come down with the
// screen on are not affected. A contact down when the screen goes off is lifted for iOS at once.
struct GoodixContactScreen { unsigned serial[2], held, hidden; };   // hidden: contacts hidden so far
static inline void goodix_contacts_screen(struct GoodixContactScreen *h, const struct GoodixContacts *c, int off, struct GoodixContactReport *r) {
    const struct GoodixContactScreen was = *h;
    unsigned kept = 0;
    h->held = 0;
    for (unsigned k = 0; k < r->count; ++k) {
        const unsigned serial = c->finger[k].serial;
        int known = 0;
        for (unsigned i = 0; i < was.held; ++i) known |= was.serial[i] == serial;
        if (off || known) { h->serial[h->held++] = serial; h->hidden += !known; continue; }
        r->id[kept] = r->id[k]; r->at[kept] = r->at[k]; ++kept;
    }
    r->count = kept;
}
