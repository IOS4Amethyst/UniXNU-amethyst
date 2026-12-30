/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Mobile data as iOS sees it: a wired Ethernet interface with a tiny network behind it. configd gives every new interface DHCP by itself
 * once its setting ConfigureNewInterfaces is there (BootWatchdogPolicy.c writes it), so this answers DHCP and ARP with the session's own address and name
 * servers and passes everything else on as bare IPv4. No CommCenter, no cellular service, no signal bars.
 *
 * Plain C without kernel calls: AmethystCellNet.cpp owns the interface, tests/net_host.c tests this. Never logged: any address. */
#ifndef AMETHYST_CELL_NET_H
#define AMETHYST_CELL_NET_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define CELL_NET_REPLY 400u        /* room for the longest answer: 14 + 20 + 8 + 300 */
#define CELL_NET_QUIET_MS 20000u   /* this long without Wi-Fi before mobile data starts */
enum {CellNetDrop = 0, CellNetForward = 1};   /* a larger result is the length of an answer */

struct cell_net {
    uint8_t mac[6], router_mac[6];
    uint8_t address[4], router[4], mask[4], dns[2][4];
    uint32_t up, mtu;
    uint64_t used, limit;          /* bytes of IP both ways since the start, and where it ends for this boot */
    uint32_t arp, asked, granted, refused, out, in, bad_out, bad_in;
};
/* Our end and the made-up router's: fixed, locally administered addresses that no radio ever sees. */
void cell_net_init(struct cell_net *n, uint64_t limit);
int cell_net_open(struct cell_net *n, const uint8_t address[4], const uint8_t dns[4], const uint8_t dns2[4], uint32_t mtu);   /* 1: usable */
void cell_net_close(struct cell_net *n);
int cell_net_full(const struct cell_net *n);
/* A frame from iOS. Forward: send *ip_bytes bytes at frame + 14 to the modem. */
int cell_net_output(struct cell_net *n, const uint8_t *frame, uint32_t bytes, uint32_t *ip_bytes, uint8_t reply[CELL_NET_REPLY]);
/* A packet from the modem: 1 and its Ethernet header, or 0. */
int cell_net_input(struct cell_net *n, const uint8_t *ip, uint32_t bytes, uint8_t header[14]);

/* When to connect. */
struct cell_policy {uint32_t seen, wifi_at, ended, retry_at, fails;};
int cell_policy_want(struct cell_policy *p, uint32_t now, int wifi, int full);
/* The session is over with this CellData state and is wanted: 1 = start again now. Waits longer after each failure, forever after a PIN. */
int cell_policy_again(struct cell_policy *p, uint32_t now, int state);
void cell_policy_online(struct cell_policy *p);
#ifdef __cplusplus
}
#endif
#endif
