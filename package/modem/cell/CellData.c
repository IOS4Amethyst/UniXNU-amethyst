/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <string.h>
#include "CellData.h"

enum {Header = 7, AnswerMs = 5000, StartMs = 60000, Tries = 3};
static const struct {uint8_t slot, service; uint16_t message;} kStep[DsDone] = {
    [DsCard] = {DataUim, 11, 0x2f},        /* Get Card Status */
    [DsActivate] = {DataUim, 11, 0x38},    /* Change Provisioning Session: what Android does with every card after the modem starts */
    [DsServing] = {DataNas, 3, 0x24},      /* Get Serving System */
    [DsPort] = {DataDpm, 0x2f, 0x20},      /* Open Port */
    [DsFormat] = {DataWda, 0x1a, 0x20},    /* Set Data Format: of the running modem, not stored */
    [DsMux] = {DataWds, 1, 0xa2},          /* Bind Mux Data Port */
    [DsBind] = {DataWds, 1, 0xaf},         /* Bind Subscription */
    [DsFamily] = {DataWds, 1, 0x4d},       /* Set IP Family */
    [DsStart] = {DataWds, 1, 0x20},        /* Start Network */
    [DsSettings] = {DataWds, 1, 0x2d},     /* Get Current Settings */
    [DsStop] = {DataWds, 1, 0x21},         /* Stop Network */
};
static const char *const kApn[] = {"web", "vodafone"};
enum {Apns = sizeof kApn / sizeof kApn[0]};

static uint32_t u16(const uint8_t *p) {return p[0] | (uint32_t)p[1] << 8;}
static uint32_t u32(const uint8_t *p) {return u16(p) | u16(p + 2) << 16;}
static int before(uint32_t now, uint32_t then) {return (int32_t)(now - then) < 0;}

int cell_data_allowed(uint32_t service, const uint8_t *body, uint32_t length) {
    if (!body || length < Header || body[0] || u16(body + 5) != length - Header) return 0;
    for (unsigned i = DsCard; i < DsDone; ++i)
        if (kStep[i].message && kStep[i].service == service && kStep[i].message == u16(body + 3)) return 1;
    return 0;
}

void cell_data_init(struct cell_data_test *t) {
    memset(t, 0, sizeof *t);
    t->app = t->pin = t->registered = -1;
}
void cell_data_hold(struct cell_data_test *t) {t->hold = 1;}
int cell_data_open(const struct cell_data_test *t) {return t->hold && t->state == 1 && t->step == DsTraffic && t->handle;}
static void end(struct cell_data_test *t, int state) {
    t->state = state;
    t->waiting = 0;
    t->handle = 0;
    memset(t->aid, 0, sizeof t->aid);
    t->aid_length = 0;
}
static void go(struct cell_data_test *t, uint32_t now, uint32_t step) {
    t->step = step;
    t->waiting = t->tries = 0;
    t->due = t->step_at = now;
    if (step == DsDone) end(t, 2);
}
/* A failure once the call may be up still hangs up. */
static void fail(struct cell_data_test *t, uint32_t now, int state) {
    if (t->handle && t->link && t->step != DsStop) {
        go(t, now, DsStop);
        t->state = state;
    } else end(t, state);
}

int cell_data_again(struct cell_data_test *t, uint32_t now) {
    if (!t->hold || !t->link || t->handle || t->state == 0 || t->state == 1 || t->state == DataFailPin) return 0;
    if (t->state == DataFailRefused) t->apn = 0;
    t->error = t->call_end = t->verbose_type = t->verbose_reason = 0;
    t->release = 0;
    t->state = 1;
    go(t, now, DsCard);
    return 1;
}

void cell_data_link(struct cell_data_test *t, int up) {
    t->link = up != 0;
    if (up) return;
    memset(t->server, 0, sizeof t->server);
    t->prepared = 0;
    if (t->state == 1) end(t, DataFailLink);
}
void cell_data_service(struct cell_data_test *t, uint32_t service, uint32_t node, uint32_t port, int up) {
    for (unsigned i = DsCard; i < DsDone; ++i) {
        if (!kStep[i].message || kStep[i].service != service) continue;
        const unsigned slot = kStep[i].slot;
        if (up && !t->server[slot].up) {
            t->server[slot].up = 1;
            t->server[slot].node = node;
            t->server[slot].port = port;
        } else if (!up && t->server[slot].node == node && t->server[slot].port == port) t->server[slot].up = t->prepared = 0;
        return;
    }
}

/* ---- messages ---- */
static void put(struct cell_data_out *o, uint8_t type, const void *value, uint32_t bytes) {   /* every field is shorter than 48 bytes */
    o->body[o->length] = type;
    o->body[o->length + 1] = (uint8_t)bytes;
    o->body[o->length + 2] = 0;
    memcpy(o->body + o->length + 3, value, bytes);
    o->length += 3 + bytes;
}
static void put32(struct cell_data_out *o, uint8_t type, uint32_t v) {
    const uint8_t b[4] = {(uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24)};
    put(o, type, b, 4);
}
static void put8(struct cell_data_out *o, uint8_t type, uint8_t v) {put(o, type, &v, 1);}
static void fields(const struct cell_data_test *t, struct cell_data_out *o) {
    static const uint8_t endpoint[8] = {4, 0, 0, 0, 1, 0, 0, 0};              /* embedded, interface 1 */
    /* one hardware port: the endpoint, then the modem's receiving pipe (ours: WAN_TX 2) and its sending one (WAN_RX 18), IPA v5.2 */
    static const uint8_t port[17] = {1, 4, 0, 0, 0, 1, 0, 0, 0, 2, 0, 0, 0, 18, 0, 0, 0};
    static const uint8_t primary[2] = {0, 1};                                 /* primary session, activate */
    uint8_t card[2 + sizeof t->aid];
    switch (t->step) {
    case DsActivate:
        put(o, 1, primary, 2);
        card[0] = 1;                                                          /* the first slot */
        card[1] = t->aid_length;
        memcpy(card + 2, t->aid, t->aid_length);
        put(o, 0x10, card, 2u + t->aid_length);
        break;
    case DsPort: put(o, 0x11, port, sizeof port); break;
    case DsFormat:                                                            /* raw IP, QMAP both ways, as the IPA's endpoints are set */
        put32(o, 0x11, 2); put32(o, 0x12, 5); put32(o, 0x13, 5); put32(o, 0x15, 32); put32(o, 0x16, 32768);
        put(o, 0x17, endpoint, 8);
        break;
    case DsMux: put(o, 0x10, endpoint, 8); put8(o, 0x11, DATA_MUX); break;
    case DsBind: put32(o, 1, 1); break;                                       /* the primary subscription */
    case DsFamily: put8(o, 1, 4); break;
    case DsStart:
        put(o, 0x14, kApn[t->apn], (uint32_t)strlen(kApn[t->apn]));
        put8(o, 0x19, 4); put8(o, 0x30, 1); put8(o, 0x35, 1);                 /* IPv4, 3GPP, an embedded call */
        break;
    case DsSettings: put32(o, 0x10, 0xa310); break;
    case DsStop: put32(o, 1, t->handle); break;
    default: break;
    }
}

/* ---- packets ---- */
static uint32_t sum(const uint8_t *p, uint32_t n, uint32_t s) {
    for (uint32_t i = 0; i < n; ++i) s += (uint32_t)p[i] << (i & 1 ? 0 : 8);
    while (s >> 16) s = (s & 0xffff) + (s >> 16);
    return s;
}
static void put16(uint8_t *p, uint32_t v) {p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v;}
static uint32_t n16(const uint8_t *p) {return (uint32_t)p[0] << 8 | p[1];}
#define DATA_SOURCE 0xc0a5u        /* our UDP port, the ping identifier and the high part of the question numbers */
static const uint8_t kPing[4] = {1, 1, 1, 1};
static uint32_t packet(const struct cell_data_test *t, int ping, uint32_t n, uint8_t *p) {
    static const uint8_t question[] = {1, 0, 0, 1, 0, 0, 0, 0, 0, 0, 7, 'e', 'x', 'a', 'm', 'p', 'l', 'e', 3, 'c', 'o', 'm', 0, 0, 1, 0, 1};
    const uint32_t body = ping ? 8 + 32 : 8 + 2 + sizeof question, total = 20 + body;
    memset(p, 0, total);
    p[0] = 0x45; put16(p + 2, total); put16(p + 4, n + 1); p[8] = 64; p[9] = ping ? 1 : 17;
    memcpy(p + 12, t->address, 4);
    memcpy(p + 16, ping ? kPing : t->dns, 4);
    put16(p + 10, ~sum(p, 20, 0) & 0xffff);
    uint8_t *b = p + 20;
    if (ping) {
        b[0] = 8; put16(b + 4, DATA_SOURCE); put16(b + 6, n);
        put16(b + 2, ~sum(b, body, 0) & 0xffff);
    } else {
        put16(b, DATA_SOURCE); put16(b + 2, 53); put16(b + 4, body);
        put16(b + 8, 0x4100 + n);
        memcpy(b + 10, question, sizeof question);
        const uint32_t check = ~sum(b, body, sum(p + 12, 8, 17 + body)) & 0xffff;
        put16(b + 6, check ? check : 0xffff);
    }
    return total;
}
void cell_data_packet(struct cell_data_test *t, uint32_t now, uint32_t mux, const uint8_t *p, uint32_t n) {
    if (t->hold || (t->step != DsTraffic && t->step != DsStop) || mux != DATA_MUX || !p) return;
    const uint32_t head = n >= 20 ? (p[0] & 15u) * 4 : 0;
    int kind = -1;
    if (n >= 28 && p[0] >> 4 == 4 && head >= 20 && n >= head + 8 && n16(p + 2) == n && !(n16(p + 6) & 0x3fff) && !memcmp(p + 16, t->address, 4) &&
        sum(p, head, 0) == 0xffff) {
        const uint8_t *b = p + head;
        const uint32_t body = n - head;
        if (p[9] == 1 && !memcmp(p + 12, kPing, 4) && b[0] == 0 && n16(b + 4) == DATA_SOURCE && n16(b + 6) < t->pings && sum(b, body, 0) == 0xffff) kind = 1;
        if (p[9] == 17 && body >= 20 && !memcmp(p + 12, t->dns, 4) && n16(b) == 53 && n16(b + 2) == DATA_SOURCE && n16(b + 4) == body &&
            n16(b + 8) - 0x4100u < t->questions && (b[10] & 0x80)) kind = 0;
    }
    if (kind < 0) {t->foreign++; return;}
    if (kind) t->echoes++; else t->answers++;
    t->rtt_ms = now - t->packet_at[kind];   /* of the newest one sent: right while answers come within a second */
}

/* ---- the sequence ---- */
int cell_data_next(struct cell_data_test *t, uint32_t now, int online, int path, struct cell_data_out *o) {
    const int hanging_up = t->state < 0 && t->step == DsStop && t->handle;
    if (!t->link || ((t->state < 0 || t->state > 1) && !hanging_up)) return 0;
    if (t->waiting) {
        if (now - t->sent_at < (t->step == DsStart ? StartMs : AnswerMs)) return 0;
        t->waiting = 0;
        t->error = -60;
        if (t->step == DsStop) {end(t, t->state < 0 ? t->state : DataFailSilent); return 0;}
        if (t->step == DsStart || t->step == DsActivate || ++t->tries >= Tries) {fail(t, now, DataFailSilent); return 0;}   /* never twice */
        t->due = now + 1000;
    }
    if (before(now, t->due)) return 0;
    if (t->step == DsOnline) {
        if (!online || !path) return 0;
        t->state = 1;
        go(t, now, DsCard);
    }
    if (t->step == DsCard && now - t->step_at > DATA_CARD_MS) {fail(t, now, DataFailCard); return 0;}
    if (t->step == DsServing && now - t->step_at > DATA_NETWORK_MS) {fail(t, now, DataFailNetwork); return 0;}
    memset(o, 0, sizeof *o);
    if (t->hold && t->release && !t->handle && t->step < DsStart) {   /* Wi-Fi came back first */
        t->step = DsDone;
        end(t, 2);
        return 0;
    }
    if (t->step == DsTraffic && t->hold) {
        if (t->release) go(t, now, DsStop);
        return 0;
    }
    if (t->step == DsTraffic) {
        if (t->questions == DATA_PINGS && t->pings == DATA_PINGS) {go(t, now, DsStop); return 0;}
        const int ping = t->questions > t->pings;
        o->packet = packet(t, ping, ping ? t->pings : t->questions, o->body);
        t->packet_at[ping] = now;
        if (ping) t->pings++; else t->questions++;
        t->due = now + (t->pings == DATA_PINGS ? 3000 : 1000);
        return 1;
    }
    const unsigned slot = kStep[t->step].slot;
    if (!t->server[slot].up) {
        if (now - t->step_at > 30000) fail(t, now, DataFailSilent);
        return 0;
    }
    t->transaction = t->transaction >= 0xffff ? 1 : t->transaction + 1;
    o->slot = slot;
    o->node = t->server[slot].node;
    o->port = t->server[slot].port;
    o->length = Header;
    o->body[1] = (uint8_t)t->transaction;
    o->body[2] = (uint8_t)(t->transaction >> 8);
    o->body[3] = (uint8_t)kStep[t->step].message;
    o->body[4] = (uint8_t)(kStep[t->step].message >> 8);
    fields(t, o);
    o->body[5] = (uint8_t)(o->length - Header);
    t->waiting = 1;
    t->sent_at = now;
    return 1;
}
void cell_data_sent(struct cell_data_test *t, uint32_t now, int result) {
    if (!result || t->step == DsTraffic) return;
    if (t->waiting) {t->error = result; t->waiting = 0; if (++t->tries >= Tries) fail(t, now, DataFailSilent); else t->due = now + 1000;}
}

static int framed(const uint8_t *p, uint32_t n) {
    uint32_t at = Header;
    if (!p || n < Header || u16(p + 5) != n - Header) return 0;
    while (at < n) {
        if (n - at < 3 || u16(p + at + 1) > n - at - 3) return 0;
        at += 3 + u16(p + at + 1);
    }
    return 1;
}
static const uint8_t *field(const uint8_t *p, uint32_t n, uint8_t type, uint32_t least, uint32_t *size) {
    for (uint32_t at = Header; at < n; at += 3 + u16(p + at + 1))
        if (p[at] == type) {
            if (size) *size = u16(p + at + 1);
            return u16(p + at + 1) >= least ? p + at + 3 : 0;
        }
    return 0;
}
/* The first card's SIM or USIM application: state, PIN and id. */
static void card(struct cell_data_test *t, const uint8_t *p, uint32_t n) {
    t->app = t->pin = -1;
    t->aid_length = 0;
    if (n < 15 || !p[8] || p[9] != 1) return;
    uint32_t at = 15;
    for (unsigned a = 0; a < p[14]; ++a) {
        if (n - at < 7) return;
        const uint8_t type = p[at], state = p[at + 1], length = p[at + 6];
        at += 7;
        if (n - at < length + 7u) return;
        if (type == 1 || type == 2) {
            t->app = state;
            t->pin = p[at + length + 1];
            if (length >= 5 && length <= sizeof t->aid) {
                memcpy(t->aid, p + at, length);
                t->aid_length = length;
            }
            return;
        }
        at += length + 7u;
    }
}
static int address(const uint8_t *body, uint32_t n, uint8_t type, uint8_t out[4]) {
    const uint8_t *v = field(body, n, type, 4, 0);
    if (!v) return 0;
    for (unsigned i = 0; i < 4; ++i) out[i] = v[3 - i];
    return out[0] && out[0] != 127 && out[0] < 224;
}

void cell_data_message(struct cell_data_test *t, uint32_t now, uint32_t slot, uint32_t node, uint32_t from, const uint8_t *body, uint32_t n) {
    if (slot >= DataServices || !t->server[slot].up || node != t->server[slot].node || from != t->server[slot].port || !framed(body, n)) return;
    const uint8_t *v;
    if (body[0] == 4) {   /* Packet Service Status: the network ended the call */
        v = slot == DataWds && u16(body + 3) == 0x22 ? field(body, n, 1, 2, 0) : 0;
        if (v && v[0] == 1 && t->handle && (t->step == DsSettings || t->step == DsTraffic)) {t->handle = 0; fail(t, now, DataFailDropped);}
        return;
    }
    if (!t->waiting || t->step >= DsDone || slot != kStep[t->step].slot || body[0] != 2 || u16(body + 1) != t->transaction || u16(body + 3) != kStep[t->step].message) return;
    v = field(body, n, 2, 4, 0);
    if (!v) return;
    t->waiting = 0;
    t->error = u16(v) ? (int32_t)u16(v + 2) : 0;
    const int ok = !u16(v);
    if (t->step == DsStop) {
        if (t->state < 0) end(t, t->state); else go(t, now, DsDone);
        return;
    }
    if (t->step == DsStart && !ok) {
        if ((v = field(body, n, 0x10, 2, 0))) t->call_end = (int32_t)u16(v);
        if ((v = field(body, n, 0x11, 4, 0))) {t->verbose_type = (int32_t)u16(v); t->verbose_reason = (int32_t)u16(v + 2);}
        if (++t->apn < Apns) {t->due = now + 3000; return;}
        t->apn = Apns - 1;
        fail(t, now, DataFailRefused);
        return;
    }
    /* 26 No Effect: it is already so */
    if (!ok && !(t->error == 26 && (t->step == DsPort || t->step == DsActivate)) && t->step != DsCard && t->step != DsServing) {fail(t, now, DataFailRefused); return;}
    uint32_t size = 0;
    switch (t->step) {
    case DsCard:
        t->due = now + 1000;
        if (!ok || !(v = field(body, n, 0x10, 9, &size))) return;
        card(t, v, size);
        if (t->app == 7) {go(t, now, DsServing); return;}
        if (t->pin == 1 || t->pin == 4 || t->pin == 5) {fail(t, now, DataFailPin); return;}   /* never answered from here */
        if (t->app == 1 && t->aid_length && !t->activated && now - t->step_at >= 3000) {
            t->activated = 1;
            go(t, now, DsActivate);
        }
        return;
    case DsActivate: go(t, now, DsCard); t->due = now + 1000; return;
    case DsServing:
        v = ok ? field(body, n, 1, 5, 0) : 0;
        t->registered = v ? v[0] : -1;
        if (v && v[0] == 1 && v[2] == 1) {   /* registered, packet service attached; the Roaming Indicator must say home (1): roaming costs money */
            const uint8_t *home = field(body, n, 0x10, 1, 0);
            if (home && *home == 1) {go(t, now, t->prepared ? DsStart : DsPort); return;}
            t->registered = home ? DataRoaming : DataRoamingUnknown;
        }
        t->due = now + 3000;
        return;
    case DsStart:
        v = field(body, n, 1, 4, 0);
        if (!v || !u32(v)) {fail(t, now, DataFailRefused); return;}
        t->handle = u32(v);
        go(t, now, DsSettings);
        t->due = now + 500;
        return;
    case DsSettings:
        v = field(body, n, 0x29, 4, 0);
        t->mtu = v ? u32(v) : 0;
        if (!address(body, n, 0x1e, t->address) || !address(body, n, 0x15, t->dns)) {fail(t, now, DataFailSettings); return;}
        if (!address(body, n, 0x16, t->dns2)) memset(t->dns2, 0, 4);
        go(t, now, DsTraffic);
        return;
    case DsFamily: t->prepared = 1; go(t, now, DsStart); return;
    default: go(t, now, t->step + 1); return;
    }
}
