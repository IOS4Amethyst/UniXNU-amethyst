/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <string.h>
#include "CellData.h"
#include "CellNet.h"

static uint32_t n16(const uint8_t *p) {return (uint32_t)p[0] << 8 | p[1];}
static uint32_t n32(const uint8_t *p) {return n16(p) << 16 | n16(p + 2);}
static void put16(uint8_t *p, uint32_t v) {p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v;}
static void put32(uint8_t *p, uint32_t v) {put16(p, v >> 16); put16(p + 2, v);}
static uint32_t sum(const uint8_t *p, uint32_t n, uint32_t s) {
    for (uint32_t i = 0; i < n; ++i) s += (uint32_t)p[i] << (i & 1 ? 0 : 8);
    while (s >> 16) s = (s & 0xffff) + (s >> 16);
    return s;
}

void cell_net_init(struct cell_net *n, uint64_t limit) {
    static const uint8_t mac[6] = {2, 'C', 'E', 'L', 'L', 1}, router[6] = {2, 'C', 'E', 'L', 'L', 2};
    memset(n, 0, sizeof *n);
    memcpy(n->mac, mac, 6);
    memcpy(n->router_mac, router, 6);
    n->limit = limit;
}
int cell_net_open(struct cell_net *n, const uint8_t address[4], const uint8_t dns[4], const uint8_t dns2[4], uint32_t mtu) {
    const uint32_t me = n32(address);
    if (!me || address[0] == 127 || address[0] >= 224 || !n32(dns) || cell_net_full(n)) return 0;
    /* The smallest network in which our address is neither the first nor the last: it has a second address for the router. */
    uint32_t host = 3;
    while (host < 0xff && (!(me & host) || (me & host) == host)) host = host << 1 | 1;
    if (!(me & host) || (me & host) == host) return 0;
    const uint32_t base = me & ~host;
    memcpy(n->address, address, 4);
    put32(n->router, (me & host) == 1 ? base + 2 : base + 1);
    put32(n->mask, ~host);
    memcpy(n->dns[0], dns, 4);
    memcpy(n->dns[1], dns2, 4);
    n->mtu = mtu >= 1280 && mtu <= 1500 ? mtu : 1500;
    n->up = 1;
    return 1;
}
void cell_net_close(struct cell_net *n) {
    n->up = 0;
    memset(n->address, 0, 4);
    memset(n->router, 0, 4);
    memset(n->dns, 0, sizeof n->dns);
}
int cell_net_full(const struct cell_net *n) {return n->used >= n->limit;}

static int arp(struct cell_net *n, const uint8_t *f, uint32_t bytes, uint8_t *r) {
    static const uint8_t kind[8] = {0, 1, 8, 0, 6, 4, 0, 1};
    if (bytes < 42 || memcmp(f + 14, kind, 8)) return CellNetDrop;
    const uint32_t target = n32(f + 38), mask = n32(n->mask), me = n32(n->address);
    if (target == me || (target & mask) != (me & mask)) return CellNetDrop;   /* silence: nobody else has our address */
    memcpy(r, f + 6, 6);
    memcpy(r + 6, n->router_mac, 6);
    put16(r + 12, 0x0806);
    memcpy(r + 14, kind, 8);
    r[21] = 2;
    memcpy(r + 22, n->router_mac, 6);
    memcpy(r + 28, f + 38, 4);
    memcpy(r + 32, f + 22, 10);
    n->arp++;
    return 42;
}
static uint8_t *option(uint8_t *at, uint8_t code, const void *value, uint8_t bytes) {
    at[0] = code;
    at[1] = bytes;
    memcpy(at + 2, value, bytes);
    return at + 2 + bytes;
}
/* b: the message after the UDP header, already known to be from port 68 to 67 */
static int dhcp(struct cell_net *n, const uint8_t *b, uint32_t bytes, uint8_t *r) {
    if (bytes < 240 || b[0] != 1 || b[1] != 1 || b[2] != 6 || memcmp(b + 28, n->mac, 6) || n32(b + 236) != 0x63825363) return CellNetDrop;
    uint32_t type = 0, wanted = n32(b + 12), server = 0;
    for (uint32_t at = 240; at < bytes && b[at] != 255;) {
        if (!b[at]) {++at; continue;}
        if (bytes - at < 2 || b[at + 1] > bytes - at - 2) return CellNetDrop;
        const uint8_t *v = b + at + 2;
        if (b[at] == 53 && b[at + 1] == 1) type = v[0];
        if (b[at] == 50 && b[at + 1] == 4) wanted = n32(v);
        if (b[at] == 54 && b[at + 1] == 4) server = n32(v);
        at += 2u + b[at + 1];
    }
    if ((type != 1 && type != 3 && type != 8) || (server && server != n32(n->router))) return CellNetDrop;
    n->asked++;
    const int no = type == 3 && wanted != n32(n->address);
    const uint8_t kind = type == 1 ? 2 : no ? 6 : 5;
    if (no) n->refused++; else if (kind == 5) n->granted++;
    memset(r, 0, 14 + 28 + 300);
    uint8_t *ip = r + 14, *udp = ip + 20, *m = udp + 8, *at = m + 240;
    static const uint8_t lease[4] = {0, 1, 0x51, 0x80};   /* a day; the link goes down when the address does */
    memcpy(r, n->mac, 6);
    memcpy(r + 6, n->router_mac, 6);
    put16(r + 12, 0x0800);
    m[0] = 2; m[1] = 1; m[2] = 6;
    memcpy(m + 4, b + 4, 4);
    memcpy(m + 10, b + 10, 2);
    if (!no) {
        memcpy(m + 12, b + 12, 4);
        if (type != 8) memcpy(m + 16, n->address, 4);
    }
    memcpy(m + 28, b + 28, 16);
    put32(m + 236, 0x63825363);
    at = option(at, 53, &kind, 1);
    at = option(at, 54, n->router, 4);
    if (!no) {
        if (type != 8) at = option(at, 51, lease, 4);
        at = option(at, 1, n->mask, 4);
        at = option(at, 3, n->router, 4);
        const int two = n32(n->dns[1]) && n32(n->dns[1]) != n32(n->dns[0]);
        at = option(at, 6, n->dns, two ? 8 : 4);
    }
    *at = 255;
    ip[0] = 0x45; put16(ip + 2, 328); ip[8] = 64; ip[9] = 17;
    memcpy(ip + 12, n->router, 4);
    if (no || (b[10] & 0x80)) put32(ip + 16, 0xffffffff); else memcpy(ip + 16, n->address, 4);
    put16(ip + 10, ~sum(ip, 20, 0) & 0xffff);
    put16(udp, 67); put16(udp + 2, 68); put16(udp + 4, 308);
    const uint32_t check = ~sum(udp, 308, sum(ip + 12, 8, 17 + 308)) & 0xffff;
    put16(udp + 6, check ? check : 0xffff);
    return 14 + 328;
}
int cell_net_output(struct cell_net *n, const uint8_t *f, uint32_t bytes, uint32_t *ip_bytes, uint8_t reply[CELL_NET_REPLY]) {
    if (!n->up || bytes < 34 || memcmp(f + 6, n->mac, 6)) return CellNetDrop;
    if (n16(f + 12) == 0x0806) return arp(n, f, bytes, reply);
    const uint8_t *ip = f + 14;
    const uint32_t head = (ip[0] & 15u) * 4, total = n16(ip + 2);
    if (n16(f + 12) != 0x0800 || ip[0] >> 4 != 4 || head < 20 || total < head || total > bytes - 14 || total > n->mtu) return CellNetDrop;
    const uint32_t to = n32(ip + 16);
    if (ip[9] == 17 && total >= head + 8 && !(n16(ip + 6) & 0x3fff) && n16(ip + head) == 68 && n16(ip + head + 2) == 67) {
        const uint32_t length = n16(ip + head + 4);
        if ((to != 0xffffffff && to != n32(n->router)) || length < 8 || length > total - head) return CellNetDrop;
        return dhcp(n, ip + head + 8, length - 8, reply);
    }
    /* Only from the session's address, and only to one host: broadcasts and multicasts stay here. */
    if (memcmp(ip + 12, n->address, 4) || !to || ip[16] >= 224 || ip[16] == 127 || to == n32(n->router) || to == (n32(n->address) | ~n32(n->mask))) {
        n->bad_out++;
        return CellNetDrop;
    }
    if (cell_net_full(n)) return CellNetDrop;
    n->used += total;
    n->out++;
    *ip_bytes = total;
    return CellNetForward;
}
int cell_net_input(struct cell_net *n, const uint8_t *ip, uint32_t bytes, uint8_t header[14]) {
    if (!n->up) return 0;
    if (bytes < 20 || bytes > 1500 || ip[0] >> 4 != 4 || (ip[0] & 15u) < 5 || (ip[0] & 15u) * 4 > bytes || n16(ip + 2) != bytes || memcmp(ip + 16, n->address, 4)) {
        n->bad_in++;
        return 0;
    }
    n->used += bytes;   /* it was received and counts, also the one that passes the limit */
    n->in++;
    memcpy(header, n->mac, 6);
    memcpy(header + 6, n->router_mac, 6);
    put16(header + 12, 0x0800);
    return 1;
}

int cell_policy_want(struct cell_policy *p, uint32_t now, int wifi, int full) {
    if (wifi || !p->seen) p->wifi_at = now;
    p->seen = 1;
    if (now - p->wifi_at > 0x40000000u) p->wifi_at = now - 0x40000000u;   /* the clock wraps after 49 days */
    return !full && now - p->wifi_at >= CELL_NET_QUIET_MS;
}
int cell_policy_again(struct cell_policy *p, uint32_t now, int state) {
    if (state == DataFailPin) return 0;
    if (!p->ended) {
        const uint32_t wait = state == 2 ? 0 : 30000u << (p->fails < 4 ? p->fails : 4);
        if (state != 2) p->fails++;
        p->retry_at = now + wait;
        p->ended = 1;
    }
    if ((int32_t)(now - p->retry_at) < 0) return 0;
    p->ended = 0;
    return 1;
}
void cell_policy_online(struct cell_policy *p) {p->fails = p->ended = 0;}
