/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "CellQuery.h"
#define CHECK(x) do { if (!(x)) { printf("FAIL line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

static uint32_t clock_ms;
static struct cell_query q;
static struct cell_out o;

static uint32_t reply(uint8_t *p, uint32_t error, const uint8_t *tlvs, uint32_t n) {
    const uint8_t head[] = {2, o.body[1], o.body[2], o.body[3], o.body[4], (uint8_t)(n + 7), (uint8_t)((n + 7) >> 8),
                            2, 4, 0, error != 0, 0, (uint8_t)error, (uint8_t)(error >> 8)};
    memcpy(p, head, sizeof head);
    if (n) memcpy(p + sizeof head, tlvs, n);
    return n + sizeof head;
}
static void answer(uint32_t error, const uint8_t *tlvs, uint32_t n) {
    uint8_t b[256];
    n = reply(b, error, tlvs, n);
    cell_data(&q, clock_ms, o.slot, o.node, o.port, b, n);
}
static void ask(unsigned slot, unsigned message) {
    CHECK(cell_next(&q, clock_ms, &o) == 1);
    CHECK(o.slot == slot && o.node == 7 && o.port == 20 + slot);
    CHECK(o.body[0] == 0 && (o.body[3] | o.body[4] << 8) == (int)message && !o.body[5] && !o.body[6]);
    CHECK(!cell_next(&q, clock_ms, &o));          /* one question at a time */
}
static void begin(uint32_t at) {
    clock_ms = at;
    cell_init(&q);
    CHECK(!cell_next(&q, clock_ms, &o));
    cell_link(&q, 1);
    CHECK(!cell_next(&q, clock_ms, &o) && q.state == 0);
    cell_service(&q, 0x31, 7, 99, 1);             /* the IPA's service is none of ours */
    cell_service(&q, 3, 7, 22, 1);
    cell_service(&q, 11, 7, 21, 1);
    CHECK(!cell_next(&q, clock_ms, &o));
    cell_service(&q, 2, 7, 20, 1);
    cell_service(&q, 2, 9, 50, 1);                /* a second one does not replace the first */
}
static const uint8_t low[] = {1, 1, 0, 1};
/* slot 1: USIM with a 16-byte AID, ready, PIN off; slot 2 empty */
#define SLOTS 0, 0, 255, 255, 255, 255, 255, 255, 2
#define SLOT1 1, 0, 0, 0, 0, 1, 2, 7, 11, 0, 0, 0, 16, 0xa0, 0, 0, 0, 0x87, 0x10, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 3, 3, 10, 1, 3, 10
static const uint8_t card[] = {0x10, 45, 0, SLOTS, SLOT1};
static const uint8_t cardFull[] = {0x10, 51, 0, SLOTS, SLOT1, 0, 0, 0, 0, 0, 0};
_Static_assert(sizeof card == 48 && sizeof cardFull == 54, "field sizes");
static const uint8_t serving[] = {1, 6, 0, 1, 1, 1, 1, 1, 8};
static const uint8_t signal_[] = {0x14, 6, 0, 0xc4, 0xf5, 0xa1, 0xff, 0x50, 0, 0x17, 4, 0, 0x9c, 0xff, 0x20, 0};

static void round_(void) {
    ask(CellDms, 0x2d); answer(0, low, sizeof low);
    ask(CellUim, 0x2f); answer(0, cardFull, sizeof cardFull);
    ask(CellNas, 0x24); answer(0, serving, sizeof serving);
    ask(CellNas, 0x4f); answer(0, signal_, sizeof signal_);
}

int main(void) {
    /* the list: every service and message, only four pass, and only without fields */
    unsigned passed = 0;
    for (unsigned s = 0; s < 256; ++s) for (unsigned m = 0; m < 65536; ++m) {
        const uint8_t b[7] = {0, 1, 0, (uint8_t)m, (uint8_t)(m >> 8), 0, 0};
        if (!cell_request_allowed(s, b, 7)) continue;
        passed++;
        CHECK((s == 2 && m == 0x2d) || (s == 11 && m == 0x2f) || (s == 3 && (m == 0x24 || m == 0x4f)));
    }
    CHECK(passed == 4);
    const uint8_t extra[11] = {0, 1, 0, 0x2d, 0, 4, 0, 1, 1, 0, 0}, kind[7] = {2, 1, 0, 0x2d, 0, 0, 0}, size[7] = {0, 1, 0, 0x2d, 0, 4, 0};
    CHECK(!cell_request_allowed(2, extra, 11) && !cell_request_allowed(2, kind, 7) && !cell_request_allowed(2, size, 7));
    CHECK(!cell_request_allowed(2, 0, 7) && !cell_request_allowed(2, extra, 6));

    /* online ends the questions at once, unless the radio's switch is set; the modes in between never pass: only the mode is asked again */
    for (unsigned online = 0; online < 2; ++online) for (unsigned m = 0; m < 256; ++m) {
        const uint8_t now[] = {1, 1, 0, (uint8_t)m};
        begin(5);
        q.online = online;
        ask(CellDms, 0x2d); answer(0, now, sizeof now);
        const int fine = m == 1 || m == 3 || m == 6 || m == 7 || (online && !m);
        if (fine) {ask(CellUim, 0x2f); continue;}
        if (!m) {CHECK(q.state == -2 && !cell_next(&q, clock_ms, &o)); continue;}
        for (unsigned i = 0; i < CELL_SETTLE_LIMIT; ++i) {
            CHECK(q.state == 1 && !cell_next(&q, clock_ms, &o) && !cell_next(&q, clock_ms + CELL_SETTLE_MS - 1, &o));
            clock_ms += CELL_SETTLE_MS;
            ask(CellDms, 0x2d); answer(0, now, sizeof now);
        }
        clock_ms += CELL_SETTLE_MS;
        CHECK(q.state == -2 && q.mode == (int)m && !cell_next(&q, clock_ms, &o) && q.sent == CELL_SETTLE_LIMIT + 1);
    }

    /* ten full rounds, also over the clock's wrap */
    begin(0xfffff000u);
    for (unsigned r = 0; r < CELL_ROUNDS; ++r) {
        CHECK(q.rounds == r);
        round_();
        CHECK(!cell_next(&q, clock_ms + CELL_ROUND_MS - 1, &o));
        clock_ms += CELL_ROUND_MS;
    }
    CHECK(q.state == 2 && q.answered == 40 && q.sent == 40 && !q.bad && !q.timeouts && !cell_next(&q, clock_ms, &o));
    CHECK(q.mode == 1 && q.cards == 2 && q.card[0].state == 1 && q.card[0].app == 7 && q.card[0].pin == 3 && q.card[1].state == 0);
    CHECK(q.registered == 1 && q.radio == 8 && q.lte_rsrp == -95 && q.nr_rsrp == -100);

    /* as on the phone: starting (5), a refusal, starting, then low power: a full set of rounds follows, and the count starts again */
    static const uint8_t starting[] = {1, 1, 0, 5}, online_[] = {1, 1, 0, 0};
    begin(5);
    ask(CellDms, 0x2d); answer(0, starting, sizeof starting); clock_ms += CELL_SETTLE_MS;
    ask(CellDms, 0x2d); answer(3, 0, 0); CHECK(q.state == 1 && q.error == 3 && q.mode == -1); clock_ms += CELL_SETTLE_MS;
    ask(CellDms, 0x2d); answer(0, starting, sizeof starting); CHECK(q.settling == 3); clock_ms += CELL_SETTLE_MS;
    for (unsigned r = 0; r < CELL_ROUNDS; ++r) {round_(); CHECK(!q.settling); clock_ms += CELL_ROUND_MS;}
    CHECK(q.state == 2 && q.answered == 43 && !q.error);
    /* online after starting still ends it without the switch */
    begin(5);
    ask(CellDms, 0x2d); answer(0, starting, sizeof starting); clock_ms += CELL_SETTLE_MS;
    ask(CellDms, 0x2d); answer(0, online_, sizeof online_); CHECK(q.state == -2 && !cell_next(&q, clock_ms, &o));

    /* wrong sender, transaction, message or slot is not an answer */
    begin(5); ask(CellDms, 0x2d);
    uint8_t b[256];
    uint32_t n = reply(b, 0, low, sizeof low);
    cell_data(&q, 5, CellUim, 7, 20, b, n); cell_data(&q, 5, CellDms, 8, 20, b, n); cell_data(&q, 5, CellDms, 7, 21, b, n);
    b[1] ^= 1; cell_data(&q, 5, CellDms, 7, 20, b, n); b[1] ^= 1;
    b[3] ^= 1; cell_data(&q, 5, CellDms, 7, 20, b, n); b[3] ^= 1;
    b[0] = 4; cell_data(&q, 5, CellDms, 7, 20, b, n); b[0] = 2;
    CHECK(q.waiting && !q.answered);
    cell_data(&q, 5, CellDms, 7, 20, b, n); CHECK(q.answered == 1);

    /* NAS says "no information" in low power: values unknown, the round goes on */
    ask(CellUim, 0x2f); answer(0, card, sizeof card);          /* the second slot is cut off: nothing half read is kept */
    CHECK(q.cards == -1 && !q.card[0].state && q.bad == 1);
    ask(CellNas, 0x24); answer(74, 0, 0); CHECK(q.registered == -1 && q.error == 74);
    ask(CellNas, 0x4f); answer(74, 0, 0); CHECK(q.lte_rsrp == 0 && q.rounds == 1 && q.state == 1);

    /* late answers, a refused send, a missing service, a lost link */
    begin(5);
    for (unsigned i = 0; i < CELL_LATE_LIMIT; ++i) {
        CHECK(cell_next(&q, clock_ms, &o));
        CHECK(!cell_next(&q, clock_ms + CELL_ANSWER_MS - 1, &o) && q.timeouts == i);
        CHECK(!cell_next(&q, clock_ms += CELL_ANSWER_MS, &o) && q.timeouts == i + 1);
        clock_ms += 1000;
    }
    CHECK(q.state == -4 && !cell_next(&q, clock_ms, &o));
    begin(5); ask(CellDms, 0x2d); cell_sent(&q, 5, -12); CHECK(q.timeouts == 1 && !q.waiting && q.step == CellMode);
    begin(5); cell_service(&q, 11, 7, 21, 0);
    ask(CellDms, 0x2d); answer(0, low, sizeof low);
    CHECK(!cell_next(&q, clock_ms, &o)); ask(CellNas, 0x24);
    cell_link(&q, 0); CHECK(q.state == -3 && q.mode == -1 && !cell_next(&q, clock_ms, &o));
    cell_link(&q, 1); CHECK(!cell_next(&q, clock_ms, &o));

    /* damaged and random answers */
    srand(1);
    for (unsigned i = 0; i < 400000; ++i) {
        begin(5);
        q.state = 1; q.step = i % CellSteps;
        CHECK(cell_next(&q, clock_ms, &o));
        const uint8_t *t[] = {low, cardFull, serving, signal_};
        const uint32_t z[] = {sizeof low, sizeof cardFull, sizeof serving, sizeof signal_};
        n = reply(b, 0, t[q.step], z[q.step]);
        if (i & 4) for (unsigned k = 0; k < 1 + i % 3; ++k) b[5 + (unsigned)rand() % (n - 5)] = (uint8_t)rand();
        if (i & 8) { n = 7 + (unsigned)rand() % (n - 6); b[5] = (uint8_t)(n - 7); b[6] = 0; }
        uint8_t *exact = malloc(n);
        memcpy(exact, b, n);
        cell_data(&q, clock_ms, o.slot, o.node, o.port, exact, n);
        free(exact);
    }
    puts("PASS cell_host");
    return 0;
}
