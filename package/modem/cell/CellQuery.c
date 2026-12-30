/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <string.h>
#include "CellQuery.h"

static const struct { uint8_t slot, service; uint16_t message; } kStep[CellSteps] = {
    [CellMode] = {CellDms, 2, 0x2d},       /* DMS Get Operating Mode */
    [CellCard] = {CellUim, 11, 0x2f},      /* UIM Get Card Status */
    [CellServing] = {CellNas, 3, 0x24},    /* NAS Get Serving System */
    [CellSignal] = {CellNas, 3, 0x4f},     /* NAS Get Signal Info */
};

static uint32_t u16(const uint8_t *p) {return p[0] | (uint32_t)p[1] << 8;}
static int32_t s16(const uint8_t *p) {return (int16_t)u16(p);}
static int before(uint32_t now, uint32_t then) {return (int32_t)(now - then) < 0;}

int cell_request_allowed(uint32_t service, const uint8_t *body, uint32_t length) {
    if (!body || length != CELL_HEADER || body[0] || u16(body + 5)) return 0;
    for (unsigned i = 0; i < CellSteps; ++i)
        if (kStep[i].service == service && kStep[i].message == u16(body + 3)) return 1;
    return 0;
}

static void forget(struct cell_query *q) {
    q->mode = q->cards = q->registered = q->radio = -1;
    q->lte_rsrp = q->nr_rsrp = 0;
    memset(q->card, 0, sizeof q->card);
}

void cell_init(struct cell_query *q) {
    memset(q, 0, sizeof *q);
    forget(q);
}

static void stop(struct cell_query *q, int state) {
    q->state = state;
    q->waiting = 0;
}

void cell_link(struct cell_query *q, int up) {
    q->link = up != 0;
    if (up) return;
    memset(q->server, 0, sizeof q->server);
    q->waiting = 0;
    if (q->state == 1) {
        forget(q);
        stop(q, -3);
    }
}

void cell_service(struct cell_query *q, uint32_t service, uint32_t node, uint32_t port, int up) {
    for (unsigned i = 0; i < CellSteps; ++i) {
        if (kStep[i].service != service) continue;
        const unsigned slot = kStep[i].slot;
        const int same = q->server[slot].up && q->server[slot].node == node && q->server[slot].port == port;
        if (up && !q->server[slot].up) {
            q->server[slot].up = 1;
            q->server[slot].node = node;
            q->server[slot].port = port;
        } else if (!up && same) {
            q->server[slot].up = 0;
        }
        return;
    }
}

static void advance(struct cell_query *q, uint32_t now) {
    q->waiting = 0;
    q->due = now;
    if (++q->step < CellSteps) return;
    q->step = 0;
    q->due = now + CELL_ROUND_MS;
    if (++q->rounds >= CELL_ROUNDS) stop(q, 2);
}

static void unanswered(struct cell_query *q, uint32_t now) {
    q->timeouts++;
    q->error = -60;
    if (++q->late >= CELL_LATE_LIMIT) {
        stop(q, -4);
        return;
    }
    /* the mode comes first: without it nothing else is asked */
    if (q->step == CellMode) {
        q->waiting = 0;
        q->due = now + 1000;
    } else {
        advance(q, now);
    }
}

int cell_next(struct cell_query *q, uint32_t now, struct cell_out *out) {
    if (!q->link || q->state < 0 || q->state > 1) return 0;
    if (q->waiting) {
        if (now - q->since >= CELL_ANSWER_MS) unanswered(q, now);
        return 0;
    }
    if (q->state == 0) {
        if (!q->server[CellDms].up) return 0;
        q->state = 1;
        q->due = now;
    }
    if (before(now, q->due)) return 0;
    const unsigned slot = kStep[q->step].slot;
    if (!q->server[slot].up) {
        if (q->step != CellMode) advance(q, now);
        return 0;
    }
    q->transaction = q->transaction >= 0xffff ? 1 : q->transaction + 1;
    out->slot = slot;
    out->node = q->server[slot].node;
    out->port = q->server[slot].port;
    const uint8_t body[CELL_HEADER] = {0, (uint8_t)q->transaction, (uint8_t)(q->transaction >> 8), (uint8_t)kStep[q->step].message,
                                       (uint8_t)(kStep[q->step].message >> 8), 0, 0};
    memcpy(out->body, body, sizeof body);
    /* set before the send: the answer may come before cell_sent */
    q->waiting = 1;
    q->since = now;
    q->sent++;
    return 1;
}

void cell_sent(struct cell_query *q, uint32_t now, int result) {
    if (result && q->waiting) unanswered(q, now);
}

/* The value of one field, or 0. The caller has checked the framing. */
static const uint8_t *field(const uint8_t *p, uint32_t n, uint8_t type, uint32_t *size) {
    for (uint32_t at = CELL_HEADER; at < n; at += 3 + u16(p + at + 1))
        if (p[at] == type) {
            *size = u16(p + at + 1);
            return p + at + 3;
        }
    return 0;
}

static int framed(const uint8_t *p, uint32_t n) {
    uint32_t at = CELL_HEADER;
    if (!p || n < CELL_HEADER || u16(p + 5) != n - CELL_HEADER) return 0;
    while (at < n) {
        if (n - at < 3 || u16(p + at + 1) > n - at - 3) return 0;
        at += 3 + u16(p + at + 1);
    }
    return 1;
}

/* Card status 0x10: four u16, a count, then per card five bytes, a count and its applications, each with an AID in the middle. */
static int cards(struct cell_query *q, const uint8_t *p, uint32_t n) {
    struct cell_query r = *q;
    uint32_t at = 9;
    if (n < 9) return 0;
    r.cards = p[8];
    memset(r.card, 0, sizeof r.card);
    for (unsigned c = 0; c < p[8]; ++c) {
        if (n - at < 6) return 0;
        const unsigned apps = p[at + 5];
        if (c < 2) r.card[c].state = p[at];
        at += 6;
        for (unsigned a = 0, taken = 0; a < apps; ++a) {
            if (n - at < 7) return 0;
            const uint8_t type = p[at], state = p[at + 1];
            const uint32_t aid = p[at + 6];
            at += 7;
            if (n - at < aid + 7) return 0;
            at += aid;
            if (c < 2 && !taken && (type == 1 || type == 2)) {   /* SIM or USIM */
                r.card[c].app = state;
                r.card[c].pin = p[at + 1];
                taken = 1;
            }
            at += 7;
        }
    }
    *q = r;
    return 1;
}

void cell_data(struct cell_query *q, uint32_t now, uint32_t slot, uint32_t node, uint32_t from, const uint8_t *body, uint32_t length) {
    uint32_t size = 0;
    if (!q->waiting || slot != kStep[q->step].slot || node != q->server[slot].node || from != q->server[slot].port) return;
    if (!framed(body, length)) {
        q->bad++;
        return;
    }
    if (body[0] != 2 || u16(body + 1) != q->transaction || u16(body + 3) != kStep[q->step].message) return;
    const uint8_t *v = field(body, length, 2, &size);
    if (!v || size != 4) {
        q->bad++;
        return;
    }
    q->answered++;
    q->late = 0;
    q->error = u16(v) ? (int32_t)u16(v + 2) : 0;
    const int ok = u16(v) == 0;
    switch (q->step) {
    case CellMode:
        v = ok ? field(body, length, 1, &size) : 0;
        q->mode = v && size == 1 ? v[0] : -1;
        /* low power, offline, persistent low power, mode-only low power: the radio is off. Online without the switch ends the questions. */
        /* Any other mode is one the modem passes through: nothing else is asked, only the mode again, for a limited time. */
        /* Online (0) is expected with the radio's switch. */
        if (!(q->online && !q->mode) && q->mode != 1 && q->mode != 3 && q->mode != 6 && q->mode != 7) {
            if (!q->mode || ++q->settling > CELL_SETTLE_LIMIT) {
                stop(q, -2);
                return;
            }
            q->waiting = 0;
            q->due = now + CELL_SETTLE_MS;
            return;
        }
        q->settling = 0;
        break;
    case CellCard:
        v = ok ? field(body, length, 0x10, &size) : 0;
        if (!v || !cards(q, v, size)) {
            q->cards = -1;
            memset(q->card, 0, sizeof q->card);
            q->bad += v != 0;
        }
        break;
    case CellServing:
        q->registered = q->radio = -1;
        v = ok ? field(body, length, 1, &size) : 0;
        if (v && size >= 5) {
            q->registered = v[0];
            if (v[4] && size >= 6) q->radio = (int8_t)v[5];
        }
        break;
    default:
        q->lte_rsrp = q->nr_rsrp = 0;
        v = ok ? field(body, length, 0x14, &size) : 0;
        if (v && size == 6) q->lte_rsrp = s16(v + 2);
        v = ok ? field(body, length, 0x17, &size) : 0;
        if (v && size == 4) q->nr_rsrp = s16(v);
        break;
    }
    advance(q, now);
}
