/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* CellData.c against a small modem and network with their own literal numbers. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "CellData.h"
#define CHECK(x) do {if (!(x)) {printf("FAIL line %d: %s (state %d step %u error %d)\n", __LINE__, #x, t.state, t.step, t.error); exit(1);}} while (0)
static struct cell_data_test t;
static struct cell_data_out o;
static uint32_t now;
static const uint32_t kService[5] = {11, 3, 0x2f, 0x1a, 1};
/* the modem */
static int roaming = 1, app, pin, activations, starts, refuse_starts, up, stops, mute, registered, no_effect, stubborn, drop_at, reply_packets;
static uint32_t messages, packets, bytes_out;
static uint16_t seen[64];

static void answer(unsigned error, const uint8_t *f, uint32_t n) {
    uint8_t b[256] = {2, o.body[1], o.body[2], o.body[3], o.body[4], (uint8_t)(n + 7), 0, 2, 4, 0, error != 0, 0, (uint8_t)error, (uint8_t)(error >> 8)};
    if (n) memcpy(b + 14, f, n);
    cell_data_message(&t, now, o.slot, o.node, o.port, b, n + 14);
}
static uint32_t get16(const uint8_t *p) {return (uint32_t)p[0] << 8 | p[1];}
static uint32_t ones(const uint8_t *p, uint32_t n, uint32_t s) {
    for (uint32_t i = 0; i + 1 < n; i += 2) s += get16(p + i);
    if (n & 1) s += (uint32_t)p[n - 1] << 8;
    while (s >> 16) s = (s & 65535) + (s >> 16);
    return s;
}
static void network(void) {
    uint8_t p[256];
    memcpy(p, o.body, o.packet);
    static const uint8_t me[4] = {10, 20, 30, 40}, dns[4] = {9, 8, 7, 6}, one[4] = {1, 1, 1, 1};
    packets++; bytes_out += o.packet;
    CHECK(up && p[0] == 0x45 && get16(p + 2) == o.packet && ones(p, 20, 0) == 0xffff && !memcmp(p + 12, me, 4) && p[8] > 30);
    uint32_t n = o.packet;
    if (p[9] == 17) {
        CHECK(!memcmp(p + 16, dns, 4) && get16(p + 22) == 53 && get16(p + 24) == n - 20 && !(p[30] & 0x80) && get16(p + 32) == 1);
        const uint32_t pseudo = ones(p + 12, 8, 17 + n - 20);
        CHECK(ones(p + 20, n - 20, pseudo) == 0xffff);
        CHECK(!memcmp(p + 40, "\7example\3com\0\0\1\0\1", 17) && n == 57);
        p[30] |= 0x80;
        memcpy(p + 22, o.body + 20, 2); memcpy(p + 20, o.body + 22, 2);
    } else {
        CHECK(p[9] == 1 && !memcmp(p + 16, one, 4) && p[20] == 8 && p[21] == 0 && ones(p + 20, n - 20, 0) == 0xffff);
        p[20] = 0;
        const uint32_t c = get16(p + 22) + 0x800;
        const uint32_t f = (c & 65535) + (c >> 16);
        p[22] = (uint8_t)(f >> 8); p[23] = (uint8_t)f;
    }
    memcpy(p + 12, o.body + 16, 4); memcpy(p + 16, me, 4);
    if (!reply_packets) return;
    now += 40;
    const uint32_t answers = t.answers, echoes = t.echoes, foreign = t.foreign;
    cell_data_packet(&t, now, 2, p, n);               /* another session's */
    CHECK(t.answers == answers && t.echoes == echoes && t.foreign == foreign);
    uint8_t wrong[256];
    static const uint32_t break_at[] = {0, 3, 9, 13, 17, 20, 21, 24, 25};   /* one damaged byte each: version, length, protocol, addresses, ports or type, ids */
    for (unsigned i = 0; i < sizeof break_at / sizeof break_at[0]; ++i) {memcpy(wrong, p, n); wrong[break_at[i]] ^= 0x55; cell_data_packet(&t, now, 1, wrong, n);}
    memset(p + n, 0, 4);
    cell_data_packet(&t, now, 1, p, n + 4);           /* longer than it says */
    const int dnsReply = p[9] == 17;
    if (dnsReply) {memcpy(wrong, p, n); memcpy(wrong + 12, p + 14, 2); memcpy(wrong + 14, p + 12, 2); cell_data_packet(&t, now, 1, wrong, n);}   /* another sender, right sum */
    CHECK(t.answers == answers && t.echoes == echoes && t.foreign == foreign + 10 + (uint32_t)dnsReply);
    cell_data_packet(&t, now, 1, p, n);
    CHECK(t.answers + t.echoes == answers + echoes + 1 && t.rtt_ms == 40);
}
static void modem(void) {
    const uint32_t service = kService[o.slot], message = o.body[3] | (uint32_t)o.body[4] << 8, n = o.length - 7;
    const uint8_t *f = o.body + 7;
    CHECK(cell_data_allowed(service, o.body, o.length) && o.node == 7 && o.port == 20 + o.slot && !o.packet);
    CHECK((o.body[5] | (uint32_t)o.body[6] << 8) == n);
    if (messages < 64) seen[messages] = (uint16_t)(service << 8 | message);
    messages++;
    if (mute == (int)(service << 8 | message)) return;
    if (service == 11 && message == 0x2f) {
        CHECK(!n);
        const uint8_t c[] = {0x10, 55, 0, 255, 255, 255, 255, 255, 255, 255, 255, 2,
                             1, 3, 3, 10, 0, 2,
                             5, 7, 11, 0, 0, 0, 6, 9, 9, 9, 9, 9, 9, 0, 0, 0, 0, 0, 0, 0,                       /* an ISIM first: not ours */
                             2, (uint8_t)app, 0, 0, 0, 0, 5, 0xa0, 1, 2, 3, 4, 0, (uint8_t)pin, 3, 10, 0, 0, 0,
                             0};
        answer(0, c, 58);
    } else if (service == 11) {

        CHECK(!memcmp(f, "\1\2\0\0\1\x10\7\0\1\5\xa0\1\2\3\4", 15));
        activations++; app = stubborn ? 1 : 7;
        answer(no_effect ? 26 : 0, 0, 0);
    } else if (service == 3) {
        const uint8_t s[] = {1, 6, 0, (uint8_t)(registered > 0 ? 1 : 2), 1, (uint8_t)(registered > 0 ? 1 : 2), 2, 1, 8, 0x10, 1, 0, (uint8_t)roaming};
        if (registered < 0 && !++registered) registered = 1;
        answer(0, s, roaming < 0 ? 9 : 13);
    } else if (service == 0x2f) {
        CHECK(n == 20 && !memcmp(f, "\x11\x11\0\1\4\0\0\0\1\0\0\0\2\0\0\0\x12\0\0\0", 20));
        answer(no_effect ? 26 : 0, 0, 0);
    } else if (service == 0x1a) {
        CHECK(n == 46 && !memcmp(f, "\x11\4\0\2\0\0\0\x12\4\0\5\0\0\0\x13\4\0\5\0\0\0", 21) && !memcmp(f + 35, "\x17\x8\0\4\0\0\0\1\0\0\0", 11));
        answer(0, 0, 0);
    } else if (message == 0xa2) {CHECK(n == 15 && !memcmp(f, "\x10\x8\0\4\0\0\0\1\0\0\0\x11\1\0\1", 15)); answer(0, 0, 0);
    } else if (message == 0xaf) {CHECK(n == 7 && !memcmp(f, "\1\4\0\1\0\0\0", 7)); answer(0, 0, 0);
    } else if (message == 0x4d) {CHECK(n == 4 && f[0] == 1 && f[3] == 4); answer(0, 0, 0);
    } else if (message == 0x20) {
        const char *want = starts ? "vodafone" : "web";
        const uint32_t l = (uint32_t)strlen(want);
        CHECK(n == l + 3 + 12 && f[0] == 0x14 && f[1] == l && !memcmp(f + 3, want, l) && !memcmp(f + 3 + l, "\x19\1\0\4\x30\1\0\1\x35\1\0\1", 12) && !up);
        starts++;
        if (starts <= refuse_starts) {answer(14, (const uint8_t *)"\x10\2\0\7\0\x11\4\0\6\0\x21\0", 12); return;}
        up = 1;
        answer(0, (const uint8_t *)"\1\4\0\x78\x56\x34\x12", 7);
    } else if (message == 0x2d) {
        CHECK(up && n == 7 && f[0] == 0x10);
        answer(0, (const uint8_t *)"\x1e\4\0\x28\x1e\x14\xa\x15\4\0\6\7\x8\x9\x29\4\0\xdc\5\0\0", 21);
    } else {
        CHECK(message == 0x21 && up && n == 7 && !memcmp(f, "\1\4\0\x78\x56\x34\x12", 7));
        up = 0; stops++;
        answer(0, 0, 0);
    }
}
static void reset(void) {
    now = 0xfffffff0u;
    app = 7; pin = 3; roaming = 1; registered = -2; activations = starts = refuse_starts = up = stops = mute = no_effect = stubborn = drop_at = 0; reply_packets = 1;
    messages = packets = bytes_out = 0;
    cell_data_init(&t);
    cell_data_link(&t, 1);
    for (unsigned i = 0; i < 5; ++i) cell_data_service(&t, kService[i], 7, 20 + i, 1);
    cell_data_service(&t, 1, 9, 60, 1);   /* a second one changes nothing */
}
static void run_(uint32_t ms) {
    for (const uint32_t start = now; now - start < ms && (t.state == 0 || t.state == 1 || t.handle); now += 50) {
        if (!cell_data_next(&t, now, 1, 1, &o)) continue;
        if (o.packet) {
            network();
            if (drop_at && (int)packets == drop_at) {
                up = 0;
                cell_data_message(&t, now, DataWds, 7, 24, (const uint8_t *)"\4\1\0\x22\0\5\0\1\2\0\1\0", 12);
            }
        } else modem();
        cell_data_sent(&t, now, 0);
    }
}
static unsigned times(uint16_t what) {
    unsigned n = 0;
    for (unsigned i = 0; i < messages && i < 64; ++i) n += seen[i] == what;
    return n;
}
int main(void) {
    unsigned passed = 0;
    for (unsigned s = 0; s < 256; ++s) for (unsigned m = 0; m < 65536; ++m) {
        const uint8_t b[7] = {0, 1, 0, (uint8_t)m, (uint8_t)(m >> 8), 0, 0};
        if (!cell_data_allowed(s, b, 7)) continue;
        passed++;
        CHECK((s == 11 && (m == 0x2f || m == 0x38)) || (s == 3 && m == 0x24) || (s == 0x2f && m == 0x20) || (s == 0x1a && m == 0x20) ||
              (s == 1 && (m == 0xa2 || m == 0xaf || m == 0x4d || m == 0x20 || m == 0x2d || m == 0x21)));
    }
    CHECK(passed == 11);

    /* nothing before the radio and the data path are there */
    reset();
    CHECK(!cell_data_next(&t, now, 0, 1, &o) && !cell_data_next(&t, now, 1, 0, &o) && t.state == 0);
    run_(200000);
    CHECK(t.state == 2 && t.step == DsDone && t.answers == 8 && t.echoes == 8 && !activations && starts == 1 && stops == 1 && !up && t.mtu == 1500 && !t.apn);
    CHECK(packets == 16 && bytes_out < 2048 && !cell_data_next(&t, now, 1, 1, &o) && !t.handle);
    for (unsigned i = 0; i < sizeof t.aid; ++i) CHECK(!t.aid[i]);

    /* the phone's case: the card waits to be activated, once and not at once */
    reset(); app = 1; run_(2500); CHECK(!activations); run_(200000); CHECK(t.state == 2 && activations == 1 && t.activated);
    reset(); app = 1; no_effect = 1; run_(200000); CHECK(t.state == 2 && activations == 1);
    reset(); app = 1; mute = 11 << 8 | 0x38; run_(200000); CHECK(t.state == DataFailSilent && t.step == DsActivate && !starts);
    reset(); app = 1; stubborn = 1; run_(200000); CHECK(t.state == DataFailCard && activations == 1 && !starts);
    /* a PIN is never answered, a missing card never activated */
    reset(); app = 2; pin = 1; run_(200000); CHECK(t.state == DataFailPin && !activations && !starts);
    reset(); app = 0; run_(200000); CHECK(t.state == DataFailCard && !activations);
    reset(); registered = -100000; run_(200000); CHECK(t.state == DataFailNetwork && !starts);
    reset(); roaming = 0; run_(200000); CHECK(t.state == DataFailNetwork && !starts && t.registered == DataRoaming);
    reset(); roaming = 2; run_(200000); CHECK(t.state == DataFailNetwork && !starts);
    reset(); roaming = -1; run_(200000); CHECK(t.state == DataFailNetwork && !starts && t.registered == DataRoamingUnknown);
    /* the second name after a refusal, and what the network said */
    reset(); refuse_starts = 1; run_(200000); CHECK(t.state == 2 && starts == 2 && t.apn == 1 && t.call_end == 7 && t.verbose_type == 6 && t.verbose_reason == 33);
    reset(); refuse_starts = 9; run_(200000); CHECK(t.state == DataFailRefused && starts == 2 && !stops && t.error == 14 && t.step == DsStart);
    /* a start without an answer is not repeated; other questions are, three times */
    reset(); mute = 1 << 8 | 0x20; run_(200000); CHECK(t.state == DataFailSilent && t.error == -60 && times(0x120) == 1);
    reset(); mute = 0x2f << 8 | 0x20; run_(200000); CHECK(t.state == DataFailSilent && t.step == DsPort && times(0x2f20) == 3);
    /* no settings: hang up, keep the reason */
    reset(); mute = 1 << 8 | 0x2d; run_(200000); CHECK(t.state == DataFailSilent && stops == 1 && !up);
    reset(); mute = 1 << 8 | 0x21; run_(200000); CHECK(t.state == DataFailSilent && t.step == DsStop && !t.handle);
    /* the network ends the call; nobody answers; the modem goes away */
    reset(); drop_at = 5; run_(200000); CHECK(t.state == DataFailDropped && packets == 5 && !stops);
    reset(); reply_packets = 0; run_(200000); CHECK(t.state == 2 && packets == 16 && !t.answers && !t.echoes && stops == 1);
    reset(); run_(9000); CHECK(t.state == 1); cell_data_link(&t, 0); CHECK(t.state == DataFailLink && !cell_data_next(&t, now, 1, 1, &o));

    /* held for iOS: no packets of our own, up until released, up again without setting the port up twice */
    static const uint8_t none[4], dropped[12] = "\4\1\0\x22\0\5\0\1\2\0\1";
    reset(); cell_data_hold(&t); CHECK(!cell_data_again(&t, now)); run_(300000);
    CHECK(cell_data_open(&t) && !packets && starts == 1 && !stops && up && !memcmp(t.dns2, none, 4) && !cell_data_again(&t, now) && times(0x1a2) == 1);
    t.release = 1; run_(5000); CHECK(t.state == 2 && stops == 1 && !up && !cell_data_open(&t));
    starts = 0; CHECK(cell_data_again(&t, now) && !t.release); run_(60000); CHECK(cell_data_open(&t) && times(0x1a2) == 1 && times(0x2f20) == 1 && times(0x14d) == 1 && up);
    /* dropped by the network, then again; another client of the modem's service needs the port set up again */
    up = 0; cell_data_message(&t, now, DataWds, 7, 24, dropped, 12); CHECK(t.state == DataFailDropped && !cell_data_open(&t) && !t.handle);
    cell_data_service(&t, 1, 7, 24, 0); cell_data_service(&t, 1, 7, 24, 1);
    starts = 0; CHECK(cell_data_again(&t, now)); run_(60000); CHECK(cell_data_open(&t) && times(0x1a2) == 2);
    /* released before it was up: no call is made */
    reset(); cell_data_hold(&t); registered = -100000; run_(5000); t.release = 1; run_(9000); CHECK(t.state == 2 && !starts && !stops);
    /* both names refused, then the first one again; never after a PIN; not while the modem is away */
    reset(); cell_data_hold(&t); refuse_starts = 2; run_(200000); CHECK(t.state == DataFailRefused && t.apn == 1); starts = refuse_starts = 0;
    CHECK(cell_data_again(&t, now) && !t.apn); run_(60000); CHECK(cell_data_open(&t));
    cell_data_link(&t, 0); CHECK(t.state == DataFailLink && !t.prepared && !cell_data_again(&t, now) && !cell_data_open(&t));
    reset(); cell_data_hold(&t); app = 2; pin = 1; run_(200000); CHECK(t.state == DataFailPin && !cell_data_again(&t, now));
    reset(); run_(200000); CHECK(t.state == 2 && !cell_data_again(&t, now) && !cell_data_open(&t));   /* the test runs once */

    /* a card status cut short at every place, in a block of exactly that size */
    for (unsigned cut = 0; cut <= 55; ++cut) for (unsigned aid = 0; aid < 256; aid += 5) {
        reset();
        while (!cell_data_next(&t, now, 1, 1, &o)) now += 50;
        static const uint8_t whole[55] = {255, 255, 255, 255, 255, 255, 255, 255, 2, 1, 3, 3, 10, 0, 2, 5, 7, 11, 0, 0, 0, 6, 9, 9, 9, 9, 9, 9, 0, 0, 0, 0, 0, 0, 0,
                                          2, 1, 0, 0, 0, 0, 5, 0xa0, 1, 2, 3, 4, 0, 3, 3, 10, 0, 0, 0, 0};
        uint8_t *b = malloc(17 + cut);
        const uint8_t head[17] = {2, o.body[1], o.body[2], 0x2f, 0, (uint8_t)(10 + cut), 0, 2, 4, 0, 0, 0, 0, 0, 0x10, (uint8_t)cut, 0};
        memcpy(b, head, 17);
        memcpy(b + 17, whole, cut);
        if (aid && cut > 21) b[17 + 21] = (uint8_t)aid;      /* a wrong length inside */
        cell_data_message(&t, now, o.slot, o.node, o.port, b, 17 + cut);
        CHECK(t.state == 1 && t.step == DsCard && t.aid_length <= 32);
        /* the field says it is longer than the message */
        reset();
        while (!cell_data_next(&t, now, 1, 1, &o)) now += 50;
        b[1] = o.body[1]; b[2] = o.body[2]; b[15] = (uint8_t)(cut + 40);
        cell_data_message(&t, now, o.slot, o.node, o.port, b, 17 + cut);
        CHECK(t.waiting && t.app == -1);
        free(b);
    }

    /* damaged answers and packets at every step */
    srand(1);
    for (unsigned r = 0; r < 4000; ++r) {
        reset(); app = r & 1 ? 1 : 7;
        for (unsigned i = 0; i < 400 && (t.state == 0 || t.state == 1); ++i, now += 100 + (uint32_t)rand() % 900) {
            const int sent = cell_data_next(&t, now, 1, 1, &o);
            uint8_t *b = malloc(120);
            const uint32_t n = (uint32_t)rand() % 120;
            for (uint32_t k = 0; k < n; ++k) b[k] = (uint8_t)(rand() & rand());
            if (sent && !o.packet && n >= 7) {memcpy(b, o.body, 5); b[0] = rand() % 9 ? 2 : 4; b[5] = (uint8_t)(n - 7); b[6] = 0;}
            uint8_t *exact = malloc(n ? n : 1);
            memcpy(exact, b, n);
            cell_data_message(&t, now, sent && !o.packet ? o.slot : (unsigned)rand() % 6, 7, sent && !o.packet ? o.port : 20 + (uint32_t)rand() % 5, exact, n);
            if (n > 20) {exact[0] = 0x45 + (uint8_t)(rand() % 3); exact[2] = 0; exact[3] = (uint8_t)n;}
            cell_data_packet(&t, now, 1, exact, n);
            free(exact); free(b);
            if (t.state == 1 && sent && !o.packet && t.waiting && rand() % 3) modem();
            if (starts > 1) {starts = 1;}
            if (t.state != 1) break;
            if (t.step == DsStart && up) up = 0;
        }
    }
    puts("PASS data_host");
}
