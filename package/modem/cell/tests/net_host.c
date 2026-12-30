/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* CellNet.c against a small DHCP client and network with their own literal numbers. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "CellNet.h"
#define CHECK(x) do {if (!(x)) {printf("FAIL line %d: %s\n", __LINE__, #x); exit(1);}} while (0)
static struct cell_net n;
static uint8_t reply[CELL_NET_REPLY];
static uint32_t ipb;
static const uint8_t kMac[6] = {2, 'C', 'E', 'L', 'L', 1}, kRouter[6] = {2, 'C', 'E', 'L', 'L', 2};
static uint32_t g16(const uint8_t *p) {return (uint32_t)p[0] * 256 + p[1];}
static uint32_t g32(const uint8_t *p) {return g16(p) * 65536 + g16(p + 2);}
static uint32_t ones(const uint8_t *p, uint32_t l, uint32_t s) {
    for (uint32_t i = 0; i + 1 < l; i += 2) s += g16(p + i);
    if (l & 1) s += (uint32_t)p[l - 1] << 8;
    while (s >> 16) s = (s & 65535) + (s >> 16);
    return s;
}
static int feed(const uint8_t *f, uint32_t l) {   /* from a block of exactly that size */
    uint8_t *b = malloc(l ? l : 1);
    memcpy(b, f, l);
    memset(reply, 0xee, sizeof reply);
    ipb = 0;
    const int r = cell_net_output(&n, b, l, &ipb, reply);
    free(b);
    CHECK(r >= 0 && r <= (int)sizeof reply);
    return r;
}
static uint32_t make_dhcp(uint8_t *f, int type, uint32_t ciaddr, uint32_t wanted, uint32_t server, uint32_t to, int broadcast) {
    memset(f, 0, 600);
    memset(f, 255, 6); memcpy(f + 6, kMac, 6); f[12] = 8;
    uint8_t *ip = f + 14, *u = ip + 20, *b = u + 8, *o = b + 240;
    ip[0] = 0x45; ip[8] = 64; ip[9] = 17;
    for (int i = 0; i < 4; ++i) {ip[12 + i] = (uint8_t)(ciaddr >> (24 - 8 * i)); b[12 + i] = ip[12 + i]; ip[16 + i] = (uint8_t)(to >> (24 - 8 * i));}
    u[1] = 68; u[3] = 67;
    b[0] = 1; b[1] = 1; b[2] = 6; memcpy(b + 4, "\1\2\3\4", 4); if (broadcast) b[10] = 0x80;
    memcpy(b + 28, kMac, 6); memcpy(b + 236, "\x63\x82\x53\x63", 4);
    *o++ = 53; *o++ = 1; *o++ = (uint8_t)type;
    *o++ = 0;
    if (wanted) {*o++ = 50; *o++ = 4; for (int i = 0; i < 4; ++i) *o++ = (uint8_t)(wanted >> (24 - 8 * i));}
    if (server) {*o++ = 54; *o++ = 4; for (int i = 0; i < 4; ++i) *o++ = (uint8_t)(server >> (24 - 8 * i));}
    *o++ = 55; *o++ = 3; *o++ = 1; *o++ = 3; *o++ = 6; *o++ = 255;
    const uint32_t total = (uint32_t)(o - ip);
    ip[2] = (uint8_t)(total >> 8); ip[3] = (uint8_t)total; u[4] = (uint8_t)((total - 20) >> 8); u[5] = (uint8_t)(total - 20);
    return total + 14;
}
static const uint8_t *opt(uint8_t code, unsigned length) {
    for (const uint8_t *o = reply + 14 + 28 + 240; o < reply + 342 && *o != 255; o += 2 + o[1]) if (*o == code) return o[1] == length ? o + 2 : 0;
    return 0;
}
static void good_reply(int r, int kind, int unicast) {
    CHECK(r == 342 && !memcmp(reply, kMac, 6) && !memcmp(reply + 6, kRouter, 6) && g16(reply + 12) == 0x800);
    CHECK(reply[14] == 0x45 && g16(reply + 16) == 328 && ones(reply + 14, 20, 0) == 65535 && g16(reply + 34) == 67 && g16(reply + 36) == 68 && g16(reply + 38) == 308);
    CHECK(ones(reply + 34, 308, ones(reply + 26, 8, 17 + 308)) == 65535 && !memcmp(reply + 26, n.router, 4));
    CHECK(unicast ? !memcmp(reply + 30, n.address, 4) : g32(reply + 30) == 0xffffffff);
    const uint8_t *b = reply + 42;
    CHECK(b[0] == 2 && !memcmp(b + 4, "\1\2\3\4", 4) && !memcmp(b + 28, kMac, 6) && opt(53, 1) && *opt(53, 1) == kind && !memcmp(opt(54, 4), n.router, 4));
}
static uint32_t make_ip(uint8_t *f, uint32_t from, uint32_t to, uint32_t total) {
    memset(f, 0, 1600);
    memcpy(f, kRouter, 6); memcpy(f + 6, kMac, 6); f[12] = 8; f[14] = 0x45; f[16] = (uint8_t)(total >> 8); f[17] = (uint8_t)total; f[23] = 6;
    for (int i = 0; i < 4; ++i) {f[26 + i] = (uint8_t)(from >> (24 - 8 * i)); f[30 + i] = (uint8_t)(to >> (24 - 8 * i));}
    return total + 14;
}
int main(void) {
    static uint8_t f[1600];
    static const uint8_t me[4] = {10, 20, 30, 41}, dns[4] = {9, 8, 7, 6}, dns2[4] = {9, 8, 7, 5}, none[4];
    const uint32_t ME = 0x0a141e29, ROUTER = 0x0a141e2a;

    /* a network around every kind of address: our own address is never its first or last, nor the router's */
    for (uint32_t last = 0; last < 65536; ++last) {
        const uint8_t a[4] = {100, 64, (uint8_t)(last >> 8), (uint8_t)last};
        cell_net_init(&n, 1000);
        const int ok = cell_net_open(&n, a, dns, none, 1500);
        const uint32_t mask = g32(n.mask), addr = g32(a), router = g32(n.router);
        if ((last & 255) == 0 || (last & 255) == 255) {CHECK(!ok && !n.up); continue;}
        CHECK(ok && n.up && (addr & mask) == (router & mask) && router != addr && (~mask & (~mask + 1)) == 0 && ~mask >= 3 && ~mask <= 255);
        CHECK((addr & ~mask) && (addr & ~mask) != ~mask && (router & ~mask) && (router & ~mask) != ~mask);
    }
    cell_net_init(&n, 1000);
    CHECK(!cell_net_open(&n, none, dns, none, 1500) && !cell_net_open(&n, me, none, none, 1500));
    CHECK(!cell_net_open(&n, (const uint8_t *)"\x7f\0\0\1", dns, none, 1500) && !cell_net_open(&n, (const uint8_t *)"\xe0\0\0\1", dns, none, 1500));
    CHECK(cell_net_open(&n, me, dns, none, 9000) && n.mtu == 1500 && cell_net_open(&n, me, dns, none, 1430) && n.mtu == 1430);

    /* discover, request, renewal, an old address, inform */
    cell_net_init(&n, 1000000);
    uint32_t l = make_dhcp(f, 1, 0, 0, 0, 0xffffffff, 0);
    CHECK(!feed(f, l));   /* the link is down */
    CHECK(cell_net_open(&n, me, dns, dns2, 1500) && g32(n.router) == ROUTER);
    good_reply(feed(f, l), 2, 1);
    CHECK(g32(reply + 42 + 16) == ME && g32(opt(1, 4)) == 0xfffffffc && g32(opt(3, 4)) == ROUTER && !memcmp(opt(6, 8), "\x9\x8\7\6\x9\x8\7\5", 8) && g32(opt(51, 4)) == 86400);
    l = make_dhcp(f, 3, 0, ME, ROUTER, 0xffffffff, 1);
    good_reply(feed(f, l), 5, 0); CHECK(g32(reply + 58) == ME && n.granted == 1);
    l = make_dhcp(f, 3, ME, 0, 0, ROUTER, 0);
    good_reply(feed(f, l), 5, 1); CHECK(g32(reply + 58) == ME && g32(reply + 54) == ME);
    l = make_dhcp(f, 3, 0, ME + 4, 0, 0xffffffff, 0);
    good_reply(feed(f, l), 6, 0); CHECK(!g32(reply + 58) && !opt(3, 4) && !opt(51, 4) && n.refused == 1);
    l = make_dhcp(f, 8, ME, 0, 0, 0xffffffff, 0);
    good_reply(feed(f, l), 5, 1); CHECK(!g32(reply + 58) && !opt(51, 4) && opt(6, 8));
    l = make_dhcp(f, 3, 0, ME, ROUTER + 9, 0xffffffff, 0); CHECK(!feed(f, l));   /* another server was chosen */
    l = make_dhcp(f, 4, 0, ME, 0, 0xffffffff, 0); CHECK(!feed(f, l));            /* decline */
    l = make_dhcp(f, 1, 0, 0, 0, 0x08080808, 0); CHECK(!feed(f, l));
    l = make_dhcp(f, 1, 0, 0, 0, 0xffffffff, 0); f[42 + 28] ^= 1; CHECK(!feed(f, l));
    CHECK(cell_net_open(&n, me, dns, dns, 1500)); l = make_dhcp(f, 1, 0, 0, 0, 0xffffffff, 0); feed(f, l); CHECK(opt(6, 4));
    CHECK(!n.used && !n.out);
    for (uint32_t cut = 0; cut <= l; ++cut) {const int r = feed(f, cut); CHECK(!r || cut == l);}

    /* cut inside: an option without its value at the very end of the frame, a message shorter than its fixed part */
    l = make_dhcp(f, 3, 0, 0, 0, 0xffffffff, 0);
    {
        uint32_t end = 42 + 240 + 3;
        f[end] = 50; f[end + 1] = 4;
        for (end += 2; end < 42 + 240 + 3 + 6; ++end) {
            const uint32_t total = end - 14;
            f[16] = (uint8_t)(total >> 8); f[17] = (uint8_t)total; f[38] = (uint8_t)((total - 20) >> 8); f[39] = (uint8_t)(total - 20);
            CHECK(!feed(f, end));
        }
        for (uint32_t body = 0; body < 240; ++body) {
            const uint32_t total = 28 + body;
            f[16] = (uint8_t)(total >> 8); f[17] = (uint8_t)total; f[38] = (uint8_t)((total - 20) >> 8); f[39] = (uint8_t)(total - 20);
            CHECK(!feed(f, 14 + total));
        }
    }

    /* ARP: everyone on the small network is the router, except us; a probe for our own address stays unanswered */
    uint8_t a[42] = {255, 255, 255, 255, 255, 255, 2, 'C', 'E', 'L', 'L', 1, 8, 6, 0, 1, 8, 0, 6, 4, 0, 1, 2, 'C', 'E', 'L', 'L', 1, 10, 20, 30, 41, 0, 0, 0, 0, 0, 0, 10, 20, 30, 42};
    CHECK(feed(a, 42) == 42 && !memcmp(reply, kMac, 6) && !memcmp(reply + 6, kRouter, 6) && g16(reply + 12) == 0x806 && g16(reply + 20) == 2 && !memcmp(reply + 22, kRouter, 6));
    CHECK(g32(reply + 28) == ROUTER && !memcmp(reply + 32, kMac, 6) && g32(reply + 38) == ME && !feed(a, 41));
    a[41] = 41; CHECK(!feed(a, 42)); memset(a + 28, 0, 4); CHECK(!feed(a, 42)); a[41] = 42; CHECK(feed(a, 42) == 42);
    a[41] = 45; CHECK(!feed(a, 42)); a[41] = 42; a[21] = 2; CHECK(!feed(a, 42)); a[21] = 1; a[11] = 9; CHECK(!feed(a, 42));

    /* packets out: exactly the IP length, without Ethernet's padding */
    l = make_ip(f, ME, 0x01010101, 40);
    CHECK(feed(f, l + 6) == CellNetForward && ipb == 40 && n.used == 40 && n.out == 1);
    CHECK(!feed(f, l - 1));
    l = make_ip(f, ME, 0x01010101, 1500); CHECK(feed(f, l) == CellNetForward && ipb == 1500);
    l = make_ip(f, ME, 0x01010101, 1501); CHECK(!feed(f, l));
    const uint32_t out = n.out;
    static const uint32_t to[] = {0, 0xffffffff, 0xe00000fb, 0x7f000001, 0x0a141e2a, 0x0a141e2b};
    for (unsigned i = 0; i < 6; ++i) {l = make_ip(f, ME, to[i], 40); CHECK(!feed(f, l));}
    l = make_ip(f, ME + 1, 0x01010101, 40); CHECK(!feed(f, l)); l = make_ip(f, 0, 0x01010101, 40); CHECK(!feed(f, l));
    CHECK(n.bad_out == 8);
    l = make_ip(f, ME, 0x01010101, 40); f[14] = 0x44; CHECK(!feed(f, l)); f[14] = 0x65; CHECK(!feed(f, l)); f[14] = 0x45; f[12] = 0x86; f[13] = 0xdd; CHECK(!feed(f, l));
    f[12] = 8; f[13] = 0; f[14] = 0x4f; CHECK(!feed(f, l));
    CHECK(n.out == out);

    /* packets in */
    uint8_t h[14];
    make_ip(f, 0x01010101, ME, 60);
    uint64_t used = n.used;
    CHECK(cell_net_input(&n, f + 14, 60, h) && !memcmp(h, kMac, 6) && !memcmp(h + 6, kRouter, 6) && g16(h + 12) == 0x800 && n.used == used + 60 && n.in == 1);
    CHECK(!cell_net_input(&n, f + 14, 59, h) && !cell_net_input(&n, f + 14, 19, h));
    make_ip(f, 0x01010101, ME + 1, 60); CHECK(!cell_net_input(&n, f + 14, 60, h));
    make_ip(f, 0x01010101, ME, 60); f[14] = 0x65; CHECK(!cell_net_input(&n, f + 14, 60, h));
    CHECK(n.bad_in == 4 && n.used == used + 60);
    cell_net_close(&n); f[14] = 0x45; CHECK(!cell_net_input(&n, f + 14, 60, h) && !g32(n.address) && !g32(n.dns[0]));

    /* the limit holds over sessions, and also counts what comes in */
    cell_net_init(&n, 3000); CHECK(cell_net_open(&n, me, dns, dns2, 1500));
    make_ip(f, 0x01010101, ME, 1500); CHECK(cell_net_input(&n, f + 14, 1500, h) && !cell_net_full(&n));
    cell_net_close(&n); CHECK(cell_net_open(&n, me, dns, dns2, 1500));
    CHECK(cell_net_input(&n, f + 14, 1500, h) && cell_net_full(&n));
    l = make_ip(f, ME, 0x01010101, 40); CHECK(!feed(f, l) && n.used == 3000);
    cell_net_close(&n); CHECK(!cell_net_open(&n, me, dns, dns2, 1500));
    cell_net_init(&n, 0); CHECK(!cell_net_open(&n, me, dns, dns2, 1500));

    /* anything at all from either side */
    srand(1);
    cell_net_init(&n, ~0ull); CHECK(cell_net_open(&n, me, dns, dns2, 1500));
    for (unsigned r = 0; r < 400000; ++r) {
        uint32_t len = r % 3 ? make_dhcp(f, rand() % 9, rand() & 1 ? ME : 0, rand() & 1 ? ME : 0, 0, 0xffffffff, rand() & 1) : make_ip(f, ME, 0x01010101, 40 + (uint32_t)rand() % 60);
        for (int k = rand() % 6; k; --k) f[(uint32_t)rand() % len] = (uint8_t)rand();
        const int v = feed(f, rand() % 4 ? len : (uint32_t)rand() % (len + 1));
        CHECK(v == 0 || v == 42 || v == 342 || (v == CellNetForward && ipb >= 20 && ipb <= 1500));
        uint8_t *b = malloc(80);
        memcpy(b, f + 14, 80);
        (void)cell_net_input(&n, b, (uint32_t)rand() % 81, h);
        free(b);
    }

    /* when: 20 s without Wi-Fi, never while it is there or the limit is reached, also over the clock's wrap */
    struct cell_policy p = {0};
    uint32_t t = 0xfffff000u;
    CHECK(!cell_policy_want(&p, t, 0, 0) && !cell_policy_want(&p, t + 19999, 0, 0) && cell_policy_want(&p, t + 20000, 0, 0) && !cell_policy_want(&p, t + 20000, 0, 1));
    CHECK(!cell_policy_want(&p, t + 30000, 1, 0) && !cell_policy_want(&p, t + 49999, 0, 0) && cell_policy_want(&p, t + 50000, 0, 0));
    for (uint64_t i = 0; i < 0x180000000ull; i += 0x4000000) {
        CHECK(cell_policy_want(&p, t + 50000 + (uint32_t)i, 0, 0));
        if (i) CHECK(cell_policy_want(&p, t + 40000 + (uint32_t)i, 0, 0));   /* 2^32 ms later this is 10 s after the start */
    }
    /* again: at once after a wanted end, 30, 60, 120, 240, 480, 480 s after failures, never after a PIN */
    memset(&p, 0, sizeof p);
    CHECK(cell_policy_again(&p, t, 2) && cell_policy_again(&p, t, 2) && !cell_policy_again(&p, t, -2) && !cell_policy_again(&p, t + 99999999, -2));
    static const uint32_t waits[] = {30, 60, 120, 240, 480, 480};
    for (unsigned i = 0; i < 6; ++i) {CHECK(!cell_policy_again(&p, t, -5)); t += waits[i] * 1000 - 1; CHECK(!cell_policy_again(&p, t, -5)); CHECK(cell_policy_again(&p, ++t, -5));}
    cell_policy_online(&p); CHECK(!cell_policy_again(&p, t, -8) && cell_policy_again(&p, t + 30000, -8));
    puts("PASS net_host");
}
