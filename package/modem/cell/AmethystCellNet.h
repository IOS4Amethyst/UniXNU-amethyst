/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef AMETHYST_CELL_NET_IF_H
#define AMETHYST_CELL_NET_IF_H
#include <stdint.h>
/* The interface en8 (AmethystCellNet.cpp), driven by the session's thread in AmethystData.cpp. */
bool cellnet_init(uint64_t limit);
/* The session is up: link on. The interface itself is made the first time. False: unusable settings or the limit is reached. */
bool cellnet_open(const uint8_t address[4], const uint8_t dns[4], const uint8_t dns2[4], uint32_t mtu);
void cellnet_close(void);
bool cellnet_full(void);
/* AmethystIpaReceive: a packet for DATA_MUX. Runs with the IPA's lock held: copies and returns. */
void cellnet_packet(void *, uint32_t mux, const uint8_t *ip, uint32_t bytes, uint32_t family);
/* wifi/WifiNet.cpp */
extern "C" int amethyst_wifi_joined(void);
extern "C" int amethyst_net_publish(const char *name, const uint8_t mac[6]);
#endif
