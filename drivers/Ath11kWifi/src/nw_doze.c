/* Lets the WPSS sleep while the phone's screen is off, the way a suspended Linux host does (ath11k_wow_op_suspend, then the SMP2P "wlan"
 * power save message in ath11k_ahb_hif_suspend). While dozing the worker runs nothing of the module: no register, no ring, no timer. An
 * interrupt of the chip, a frame to send, a request or the screen ends it, and the module resumes completely before anything else runs. */
#include "lx_pci.h"
#include "lx_plat.h"
#include <net/mac80211.h>
#include "core.h"
#include "mac.h"
#include "wmi.h"
#include "wow.h"
#include "nw_mainline.h"
#include "nw_control_endpoint.h"
#include "nw_wifi.h"
#include "nw_doze.h"

int nw_wow_recover(struct ath11k *ar);       /* the staged wow.c */
void lx_irq_raise_all(void);
static unsigned wanted, hold = NW_DOZE_HOLD_MIN, vectors, seen, delivered;
static u64 quiet_since, asleep_since, asleep_ms, ask_again;
volatile int nw_wifi_doze_result[8];         /* now (1 asleep, negative: not_now), dozes, last error, failures, last reason, seconds asleep, ms to enter, ms to leave */

void nw_wifi_doze(int enabled) { __atomic_store_n(&wanted, enabled ? 1u : 0u, __ATOMIC_RELEASE); }
void nw_doze_vectors(unsigned bits) { if (nw_doze_state == NW_DOZE_ASLEEP) vectors |= bits; }
void nw_doze_delivery(int on) { delivered = on; }
void nw_doze_forget(void) { lx_irq_hold(0); ask_again = 0; nw_doze_state = NW_DOZE_AWAKE; vectors = 0; quiet_since = 0; nw_wifi_doze_result[0] = 0; }   /* the WPSS died */

static int linked(void) { struct nw_wifi_status s; nw_wifi_status_get(&s); return s.state == NW_STA_UP; }
static int reason(void) {
  return nw_doze_reason(__atomic_load_n(&wanted, __ATOMIC_ACQUIRE), linked(), vectors, nw_mainline_pending(), nw_wifi_control_pending(), nw_mainline_requested()); }
int nw_doze_blocks_wait(void) { return vectors || (lx_now_ms() >= ask_again && reason() != NW_DOZE_STAY); }

/* The one connected station this board has, or NULL when something else is going on. */
static struct ath11k_vif *station(struct ath11k *ar) {
  struct ath11k_vif *arvif, *found = NULL;
  list_for_each_entry(arvif, &ar->arvifs, list) {
    if (found || arvif->vdev_type != WMI_VDEV_TYPE_STA || !arvif->is_up) return NULL;
    found = arvif;
  }
  return found; }

static void failed(int error) {
  nw_wifi_doze_result[2] = error; nw_wifi_doze_result[3] = nw_wifi_doze_result[3] + 1;
  hold = NW_DOZE_HOLD_MAX; }

/* Awake although a doze is wanted: why, as a negative number in the first result. */
static int not_now(int why) { nw_wifi_doze_result[0] = -why; return 0; }

static int enter(struct ieee80211_hw *hw) {
  struct ath11k *ar = hw->priv; struct ath11k_base *ab = ar->ab;
  u8 address[4]; struct ath11k_vif *arvif;
  if (ar->state != ATH11K_STATE_ON || test_bit(ATH11K_FLAG_CRASH_FLUSH, &ab->dev_flags) || test_bit(ATH11K_FLAG_RECOVERY, &ab->dev_flags)) return not_now(4);
  if (ar->scan.state != ATH11K_SCAN_IDLE) return not_now(5);
  if (!ar->wow.max_num_patterns) return not_now(6);      /* the firmware offers no WoW */
  if (ab->wmi_ab.wlan_resource_config.rx_decap_mode != ATH11K_HW_TXRX_NATIVE_WIFI) return not_now(7);
  if (!nw_mainline_ipv4(address)) return not_now(8);
  if (!(arvif = station(ar))) return not_now(9);
  /* Wake for every frame to our own address, for a neighbour asking for one of our IPv6 addresses and for router advertisements. The
   * firmware answers ARP for the IPv4 address itself; other multicast is dropped until the station wakes (ath11k_wow_set_hw_filter). */
  static const u8 neighbour[3] = { 0x33, 0x33, 0xff }, nodes[6] = { 0x33, 0x33, 0, 0, 0, 1 }, all6 = 0x3f, all3 = 0x07;
  struct cfg80211_pkt_pattern patterns[3] = {
    { .mask = &all6, .pattern = arvif->vif->addr, .pattern_len = 6 },
    { .mask = &all3, .pattern = neighbour, .pattern_len = 3 },
    { .mask = &all6, .pattern = nodes, .pattern_len = 6 } };
  struct cfg80211_wowlan request = { .disconnect = true, .patterns = patterns, .n_patterns = 3 };
  const u64 began = lx_now_ms();
  nw_doze_state = NW_DOZE_CHANGING; vectors = 0;
  mutex_lock(&ar->conf_mutex);
  memcpy(arvif->arp_ns_offload.ipv4_addr[0], address, 4); arvif->arp_ns_offload.ipv4_count = 1;
  memcpy(arvif->arp_ns_offload.mac_addr, arvif->vif->addr, ETH_ALEN);
  mutex_unlock(&ar->conf_mutex);
  int error = ath11k_wow_op_suspend(hw, &request);
  nw_wifi_doze_result[6] = (int)(lx_now_ms() - began);
  if (error) {
    failed(error); error = nw_wow_recover(ar); nw_doze_state = NW_DOZE_AWAKE; lx_irq_raise_all();
    lx_log(4, "wifi: doze refused after %d ms (undone: %d)", nw_wifi_doze_result[6], error); return 0;
  }
  nw_doze_state = NW_DOZE_ASLEEP; asleep_since = lx_now_ms(); ask_again = 0;
  if (!vectors) lx_irq_hold(1);
  nw_wifi_doze_result[0] = 1; nw_wifi_doze_result[1] = nw_wifi_doze_result[1] + 1;
  return 1; }

/* Until the chip's first interrupt it may still sleep, and a register access then resets the phone (kaud171: the dispatcher's overdue
 * backstop ran every ring handler right after the wake message). So the hold stays on while the resume waits; when the chip never
 * answers, nothing is undone or touched: it counts as asleep and is asked again later. Returns 1 when awake. */
static int leave(struct ieee80211_hw *hw, int why) {
  struct ath11k *ar = hw->priv; const u64 began = lx_now_ms(), slept = began - asleep_since;
  nw_doze_state = NW_DOZE_CHANGING;
  if (vectors) lx_irq_hold(0);      /* the chip woke us */
  int error = ath11k_wow_op_resume(hw);
  if (error && lx_irq_held()) {
    failed(error); ar->state = ATH11K_STATE_ON; nw_wifi_doze_result[4] = why; nw_wifi_doze_result[7] = (int)(lx_now_ms() - began);
    nw_doze_state = NW_DOZE_ASLEEP; ask_again = lx_now_ms() + NW_DOZE_ASK_AGAIN;
    lx_log(3, "wifi: the chip does not wake (%d, reason %d): left alone", error, why); return 0;
  }
  lx_irq_hold(0);
  if (error) { failed(error); lx_log(3, "wifi: waking from a doze failed: %d (undone: %d)", error, nw_wow_recover(ar)); }
  else hold = nw_doze_next_hold(hold, slept);
  nw_doze_state = NW_DOZE_AWAKE; vectors = 0;
  lx_irq_raise_all();      /* every handler looks at its rings once: their interrupts were off */
  asleep_ms += slept; quiet_since = lx_now_ms();
  nw_wifi_doze_result[0] = 0; nw_wifi_doze_result[4] = why; nw_wifi_doze_result[5] = (int)(asleep_ms / 1000);
  nw_wifi_doze_result[7] = (int)(lx_now_ms() - began); return 1; }

/* First in nw_wifi_step; nonzero: dozing, nothing else of the module may run in this step. */
int nw_doze_step(struct ieee80211_hw *hw) {
  if (nw_doze_state == NW_DOZE_ASLEEP) {
    lx_plat->poll();       /* takes the interrupts; nw_wifi_poll starts nothing meanwhile */
    const int why = reason();
    if (why == NW_DOZE_STAY || (!vectors && lx_now_ms() < ask_again)) return 1;
    return !leave(hw, why);
  }
  const u64 now = lx_now_ms(); const unsigned traffic = nw_mainline_traffic;
  if (traffic != seen || !quiet_since) { seen = traffic; quiet_since = now; }
  if (!hw || !__atomic_load_n(&wanted, __ATOMIC_ACQUIRE)) return 0;
  if (!delivered) return not_now(1);
  if (nw_wifi_doze_result[3] >= NW_DOZE_FAILURES) return not_now(2);
  if (!nw_wifi_power_save_result[0]) return not_now(3);
  if (now - quiet_since < hold || reason() != NW_DOZE_STAY || lx_next_wait_ms(1000) == 0) return 0;
  return enter(hw); }
