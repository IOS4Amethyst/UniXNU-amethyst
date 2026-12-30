#!/bin/bash
# Runs drivers/Ath11kWifi/tests/doze_test.c on the PC.
set -euo pipefail; cd "$(dirname "$0")/../drivers/Ath11kWifi"; T=$(mktemp -d); trap 'rm -rf "$T"' EXIT; mkdir -p "$T/net" "$T/src"
cat > "$T/stub.h" <<'H'
#pragma once
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
typedef uint8_t u8; typedef uint32_t u32; typedef uint64_t u64;
#define ETH_ALEN 6
enum { WMI_VDEV_TYPE_STA = 2, ATH11K_STATE_ON = 1, ATH11K_SCAN_IDLE = 0, ATH11K_HW_TXRX_NATIVE_WIFI = 1, ATH11K_FLAG_CRASH_FLUSH = 1, ATH11K_FLAG_RECOVERY = 2, NW_STA_IDLE = 1, NW_STA_UP = 6 };
struct vif { u8 addr[6]; };
struct ath11k_vif { struct vif *vif; int vdev_type, is_up; struct { u8 ipv4_addr[2][4]; u32 ipv4_count; u8 mac_addr[6]; } arp_ns_offload; };
struct ath11k_base { unsigned long dev_flags; struct { struct { int rx_decap_mode; } wlan_resource_config; } wmi_ab; };
struct ath11k { struct ath11k_base *ab; int state, conf_mutex; struct { int state; } scan; struct { u32 max_num_patterns; } wow; struct ath11k_vif *arvifs; };
struct ieee80211_hw { void *priv; }; struct nw_wifi_status { unsigned state; };
struct cfg80211_pkt_pattern { const u8 *mask, *pattern; int pattern_len, pkt_offset; };
struct cfg80211_wowlan { bool disconnect; struct cfg80211_pkt_pattern *patterns; int n_patterns; };
struct lx_platform { void (*poll)(void); }; extern const struct lx_platform *lx_plat; extern volatile int nw_wifi_power_save_result[3];
#define list_for_each_entry(p, h, m) for (p = *(h); p; p = NULL)
#define test_bit(b, w) ((*(w) >> (b)) & 1)
#define mutex_lock(m) ((void)(m))
#define mutex_unlock(m) ((void)(m))
static inline void lx_log(int l, const char *f, ...) { (void)l; (void)f; }
void lx_irq_hold(int); int lx_irq_held(void); u64 lx_now_ms(void); unsigned lx_next_wait_ms(unsigned); void nw_wifi_status_get(struct nw_wifi_status *); int nw_wifi_control_pending(void);
int ath11k_wow_op_suspend(struct ieee80211_hw *, struct cfg80211_wowlan *); int ath11k_wow_op_resume(struct ieee80211_hw *);
H
cp src/nw_doze.c src/nw_doze.h src/nw_mainline.h "$T/src/"; mkdir "$T/tests"; cp tests/doze_test.c "$T/tests/"
for h in lx_pci lx_plat core mac wmi wow nw_control_endpoint nw_wifi; do echo '#include "stub.h"' > "$T/src/$h.h"; done; echo > "$T/net/mac80211.h"
gcc -std=gnu11 -Wall -Wextra -Wno-unused-parameter -fsanitize=address,undefined -I"$T" -o "$T/t" "$T/tests/doze_test.c"; "$T/t"
