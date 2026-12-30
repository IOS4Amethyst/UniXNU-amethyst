/* Start the original cfg80211/mac80211 stack and ath11k on the WCN6750's hybrid bus (ath11k_ahb), the WPSS's router as the QRTR endpoint. */
#include "lx_pci.h"
#include "lx_plat.h"
#include <net/mac80211.h>
#include "core.h"
#include "debug.h"
#include "mac.h"
#include "peer.h"
#include "hif.h"
#include "nw_qrtr.h"
#include "nw_mainline.h"
#include "nw_wifi.h"
#include "nw_board.h"
#include "nw_events.h"
#include "nw_control_endpoint.h"

int lx_register_ath11k_ahb_driver(void);
void lx_unregister_ath11k_ahb_driver(void);

struct nw_wifi_stats nw_wifi_stats;
volatile unsigned nw_wifi_options;   /* (nw_abi.h) */
static struct ieee80211_hw *g_hw;
void nw_wifi_hw_ready(struct ieee80211_hw *hw) { g_hw = hw; }
int lx_init_cfg80211_init(void);
int lx_init_ieee80211_init(void);
void lx_exit_cfg80211_exit(void);
void lx_exit_ieee80211_exit(void);
static bool cfg_started, mac_started, ahb_started;

/* The address of a radio whose firmware reports none (or a random default one): the board's file wlan_mac.bin (text, the address as twelve hex digits after the
 * last '='), else a locally administered address made up once. */
static int hexval(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; }
void nw_board_mac(u8 *a) {
  static u8 made[6]; static int have;
  const u8 *d; size_t n;
  if (!have && lx_plat->fw_get && !lx_plat->fw_get("wlan_mac.bin", &d, &n)) {
    size_t s = 0; for (size_t i = 0; i < n; i++) if (d[i] == '=') s = i + 1;
    u8 m[6]; size_t k = 0;
    for (size_t i = s; i < n && k < 12; i++) { int v = hexval((char)d[i]); if (v < 0) { if (k) break; continue; } m[k / 2] = (u8)(k & 1 ? m[k / 2] << 4 | v : v); k++; }
    if (k == 12 && is_valid_ether_addr(m)) { memcpy(made, m, 6); have = 1; lx_log(6, "wifi: address from wlan_mac.bin"); }
  }
  if (!have) {
    for (int i = 0; i < 6; i++) made[i] = (u8)(lx_random_u32() ^ lx_now_ms() >> (i * 3));
    made[0] = (made[0] & 0xfe) | 0x02; have = 1; lx_log(4, "wifi: the firmware and the board give no address: a made-up one is used");
  }
  memcpy(a, made, 6); }

void nw_wifi_irq_mode(int delivered) { lx_irq_polling(!delivered); nw_doze_delivery(delivered); }
uint32_t nw_wifi_irq_vectors(void) { return nw_board ? lx_irq_mask(nw_board->irq_base, 32) : 0; }
void nw_wifi_irq_backstop(unsigned ms) { lx_irq_backstop_ms = ms; }
void nw_wifi_poll(void) { if (nw_doze_state) return; nw_mainline_poll(); nw_wifi_control_poll(); }
void nw_wifi_irq_pending(uint32_t vectors) {
  if (!nw_board) return;
  nw_doze_vectors(vectors);
  while (vectors) {
    unsigned bit = __builtin_ctz(vectors); vectors &= vectors - 1;
    lx_irq_raise(nw_board->irq_base + bit);
  }
}
unsigned nw_wifi_wait_ms(unsigned maximum) {
  if (nw_doze_state) return nw_doze_blocks_wait() ? 0 : maximum;   /* the module's timers wait for the wake */
  return nw_mainline_pending() || nw_wifi_control_pending() ? 0 : lx_next_wait_ms(maximum);
}
void nw_wifi_set_platform(const struct lx_platform *p) { lx_plat = p; }
/* The station's transmit and link counters (ath11k keeps per-peer rates in its station records; the mainline runtime's cached values serve). */
void nw_wifi_tx_reasons(char *b, int n) { if (n) b[0] = 0; }
void nw_wifi_link_state(char *text, int size) {
  struct nw_wifi_status state; nw_wifi_status_get(&state);
  text[0] = 0;
  if (!g_hw || state.state != NW_STA_UP) return;
  snprintf(text, size, "freq %u rssi %d tx %u.%u Mbps", state.freq_mhz, state.signal_dbm, state.tx_rate_100kbps / 10, state.tx_rate_100kbps % 10);
}
/* The negotiated link from the station record mac80211 filled at association (the capabilities both sides have) and ath11k's last transmit
 * rate. ath11k has no hook that reports either, so nw_wifi_step asks once a second. No firmware request. */
static void link_refresh(void) {
  static const char *const names[] = { "?", "802.11a/b/g", "802.11n", "802.11ac", "802.11ax" };
  struct ath11k *ar = g_hw->priv; struct nw_wifi_status state; nw_wifi_status_get(&state);
  if (state.state != NW_STA_UP) return;
  unsigned phy = NW_PHY_UNKNOWN, width = 20, nss = 0; struct rate_info rate = {}; struct ath11k_vif *arvif;
  list_for_each_entry(arvif, &ar->arvifs, list) {
    if (!ether_addr_equal(arvif->bssid, state.bssid)) continue;
    spin_lock_bh(&ar->ab->base_lock);
    struct ath11k_peer *peer = ath11k_peer_find(ar->ab, arvif->vdev_id, arvif->bssid);
    if (peer && peer->sta) {
      const struct ieee80211_link_sta *link = &peer->sta->deflink;
      phy = link->he_cap.has_he ? NW_PHY_HE : link->vht_cap.vht_supported ? NW_PHY_VHT : link->ht_cap.ht_supported ? NW_PHY_HT : NW_PHY_LEGACY;
      width = link->bandwidth == IEEE80211_STA_RX_BW_160 ? 160 : link->bandwidth == IEEE80211_STA_RX_BW_80 ? 80 : link->bandwidth == IEEE80211_STA_RX_BW_40 ? 40 : 20;
      nss = link->rx_nss; rate = ath11k_sta_to_arsta(peer->sta)->last_txrate;
    }
    spin_unlock_bh(&ar->ab->base_lock);
    break;
  }
  if (phy == NW_PHY_UNKNOWN) return;
  const unsigned tx = rate.legacy || rate.flags ? cfg80211_calculate_bitrate(&rate) : 0;
  if (nw_mainline_link_update(state.bssid, phy, width, nss, tx))
    lx_log(6, "wifi: link %s %u MHz nss %u tx %u.%u Mbps freq %u rssi %d", names[phy], width, nss, tx / 10, tx % 10, state.freq_mhz, state.signal_dbm);
}
/* The receive rings as the host sees them (worker only): free entries in the refill and monitor-status refill rings, entries waiting in
 * the REO destination, REO exception, WBM receive release and RXDMA error rings; -1 for a ring that was never set up. */
static int ring_count(struct ath11k_base *ab, struct dp_srng *r, int dst) {
  if (!r->vaddr) return -1;
  struct hal_srng *s = &ab->hal.srng_list[r->ring_id]; spin_lock_bh(&s->lock);
  int n = dst ? ath11k_hal_srng_dst_num_free(ab, s, true) : ath11k_hal_srng_src_num_free(ab, s, true); spin_unlock_bh(&s->lock); return n; }
void nw_wifi_rx_state(char *b, int n) {
  if (n) b[0] = 0;
  if (!g_hw) return;
  struct ath11k *ar = g_hw->priv; struct ath11k_base *ab = ar->ab; struct ath11k_dp *dp = &ab->dp;
  snprintf(b, n, "refill %d mon %d reo %d %d %d %d exc %d rel %d err %d",
           ring_count(ab, &ar->dp.rx_refill_buf_ring.refill_buf_ring, 0), ring_count(ab, &ar->dp.rx_mon_status_refill_ring[0].refill_buf_ring, 0),
           ring_count(ab, &dp->reo_dst_ring[0], 1), ring_count(ab, &dp->reo_dst_ring[1], 1), ring_count(ab, &dp->reo_dst_ring[2], 1),
           ring_count(ab, &dp->reo_dst_ring[3], 1), ring_count(ab, &dp->reo_except_ring, 1), ring_count(ab, &dp->rx_rel_ring, 1),
           ring_count(ab, &ar->dp.rxdma_err_dst_ring[0], 1)); }
/* The receive rings' raw pointers, for the firmware's rx asserts (wal_rx_fill_remote_pkt): entries filled (head - tail) per ring, with the
 * lowest and highest fill seen by nw_wifi_ring_sample since the last report. Pointers are read where the hardware and firmware keep them
 * (the RDP/WRP shadow pages), the host's own from the ring state: no register access and no ring lock, so it also runs after the WPSS died.
 * Source rings (host or firmware puts buffers in): refill, the per-MAC buffer rings (filled by the firmware from refill), the monitor
 * status refill ring. Destination rings (frames out): REO 0-3, REO exception, WBM receive release, RXDMA error. */
enum { NW_RINGS = 11 };
static const char *const ring_names[NW_RINGS] = { "refill", "mac0", "mac1", "mon", "reo0", "reo1", "reo2", "reo3", "exc", "rel", "err" };
static int ring_min[NW_RINGS] = { [0 ... NW_RINGS - 1] = -1 }, ring_max[NW_RINGS] = { [0 ... NW_RINGS - 1] = -1 };
static struct dp_srng *ring_at(struct ath11k *ar, int i) {
  struct ath11k_dp *dp = &ar->ab->dp;
  switch (i) {
  case 0: return &ar->dp.rx_refill_buf_ring.refill_buf_ring;
  case 1: case 2: return &ar->dp.rx_mac_buf_ring[i - 1];
  case 3: return &ar->dp.rx_mon_status_refill_ring[0].refill_buf_ring;
  case 4: case 5: case 6: case 7: return &dp->reo_dst_ring[i - 4];
  case 8: return &dp->reo_except_ring;
  case 9: return &dp->rx_rel_ring;
  default: return &ar->dp.rxdma_err_dst_ring[0];
  } }
/* Entries filled, or -1 for a ring never set up; *hp and *tp get the raw byte offsets (in 32-bit words, as the hardware counts). */
static int ring_fill(struct ath11k_base *ab, struct dp_srng *r, u32 *hp, u32 *tp, u32 *entries) {
  *hp = *tp = *entries = 0;
  if (!r->vaddr) return -1;
  struct hal_srng *s = &ab->hal.srng_list[r->ring_id];
  if (!s->initialized || !s->ring_size || !s->entry_size) return -1;
  const bool lmac = s->flags & HAL_SRNG_FLAGS_LMAC_RING;
  if (s->ring_dir == HAL_SRNG_DIR_SRC) {
    *hp = lmac ? READ_ONCE(*s->u.src_ring.hp_addr) : s->u.src_ring.hp;
    *tp = READ_ONCE(*s->u.src_ring.tp_addr);
  } else {
    *hp = READ_ONCE(*s->u.dst_ring.hp_addr);
    *tp = lmac ? READ_ONCE(*s->u.dst_ring.tp_addr) : s->u.dst_ring.tp;
  }
  *entries = s->num_entries;
  return (int)(((*hp + s->ring_size - *tp) % s->ring_size) / s->entry_size); }
void nw_wifi_ring_sample(void) {
  if (!g_hw) return;
  struct ath11k *ar = g_hw->priv;
  for (int i = 0; i < NW_RINGS; i++) {
    u32 hp, tp, e; const int f = ring_fill(ar->ab, ring_at(ar, i), &hp, &tp, &e);
    if (f < 0) continue;
    if (ring_min[i] < 0 || f < ring_min[i]) ring_min[i] = f;
    if (f > ring_max[i]) ring_max[i] = f;
  } }
/* "name fill/entries [min-max] hp:tp" per ring, rings separated by '|' (refill, mac0, mac1, mon are source rings). Resets the minima and maxima. */
void nw_wifi_ring_state(char *b, int n) {
  if (n) b[0] = 0;
  if (!g_hw || n <= 0) return;
  struct ath11k *ar = g_hw->priv; int at = 0;
  for (int i = 0; i < NW_RINGS && at < n; i++) {
    u32 hp, tp, e; const int f = ring_fill(ar->ab, ring_at(ar, i), &hp, &tp, &e);
    at += snprintf(b + at, n - at, "%s%s %d/%u [%d-%d] %x:%x", i ? "|" : "", ring_names[i], f, e, ring_min[i], ring_max[i], hp, tp);
    ring_min[i] = -1; ring_max[i] = f < 0 ? -1 : f;
  } }
/* Receive buffer ownership history: dp_rx.c's idr_alloc and idr_remove on buffer idrs come here (prepare-ath11k.sh), recorded with the
 * dp_rx.c line, the cookie (buffer id), the buffer's data pointer and which idr (1 refill, 2 monitor status, 0 other). */
#define NW_RXH 2048
struct nw_rxh { u32 seq; u16 line; u8 op, ring; u32 id; const void *data; };
static struct nw_rxh nw_rxh_log[NW_RXH];
static u32 nw_rxh_seq;
static u8 nw_rxh_ring(struct idr *idr) {
  if (!g_hw) return 0;
  struct ath11k *ar = g_hw->priv;
  if (idr == &ar->dp.rx_refill_buf_ring.bufs_idr) return 1;
  if (idr == &ar->dp.rx_mon_status_refill_ring[0].bufs_idr) return 2;
  return 0; }
static void nw_rxh_put(u8 op, struct idr *idr, u32 id, const void *ptr, int line) {
  struct nw_rxh *h = &nw_rxh_log[nw_rxh_seq % NW_RXH];
  h->seq = nw_rxh_seq++; h->line = line; h->op = op; h->ring = nw_rxh_ring(idr); h->id = id;
  h->data = ptr ? ((const struct sk_buff *)ptr)->data : NULL; }
int nw_rxh_alloc(struct idr *idr, void *ptr, int start, int end, gfp_t gfp, int line) {
  const int id = idr_alloc(idr, ptr, start, end, gfp);
  if (id >= 0) nw_rxh_put(1, idr, id, ptr, line);
  return id; }
void nw_rxh_remove(struct idr *idr, unsigned long id, int line) {
  nw_rxh_put(2, idr, id, idr_find(idr, id), line);
  idr_remove(idr, id); }
/* The history of cookie id on the refill ring and of the buffer at data, newest last (at most 16 lines). */
static int nw_rxh_match(const struct nw_rxh *h, u32 id, const void *data) {
  return (h->ring == 1 && h->id == id) || (data && h->data == data); }
static void nw_rxh_print(u32 id, const void *data) {
  const u32 n = nw_rxh_seq < NW_RXH ? nw_rxh_seq : NW_RXH;
  unsigned matches = 0, seen = 0;
  for (u32 s = nw_rxh_seq - n; s != nw_rxh_seq; s++) matches += nw_rxh_match(&nw_rxh_log[s % NW_RXH], id, data);
  lx_log(6, "rxh: %u of the last %u events for id %x / data %p", matches, n, id, data);
  for (u32 s = nw_rxh_seq - n; s != nw_rxh_seq; s++) {
    const struct nw_rxh *h = &nw_rxh_log[s % NW_RXH];
    if (!nw_rxh_match(h, id, data) || ++seen + 16 <= matches) continue;
    lx_log(6, "rxh -%u %s r%u id %x line %u data %p", nw_rxh_seq - s, h->op == 1 ? "alloc" : "free", h->ring, h->id, h->line, h->data);
  } }
/* When the WPSS dies in wal_rx_fill_remote_pkt (its DMA copy out of a host receive buffer never completed), the buffer it last named:
 * whether ath11k still holds that cookie on the refill ring, at which address, and the buffer's first 0x80 bytes (the receive TLVs the
 * firmware's second copy takes its length from, bytes 0x64-0x67). */
extern u32 nw_fwr_addr, nw_fwr_addr_hi, nw_fwr_cookie, nw_fwr_cookie_addr;
void nw_wifi_remote_dump(void) {
  if (!g_hw) return;
  struct ath11k *ar = g_hw->priv;
  struct dp_rxdma_ring *rx = &ar->dp.rx_refill_buf_ring;
  lx_log(6, "remote: last ind %x:%x, cookie %x buffer %x", nw_fwr_addr_hi, nw_fwr_addr, nw_fwr_cookie, nw_fwr_cookie_addr);
  const u32 ids[2] = { nw_fwr_cookie & 0x3ffff, (nw_fwr_cookie & 0x3ffff) + 1 };
  for (int k = 0; k < 2; k++) {
    spin_lock_bh(&rx->idr_lock);
    struct sk_buff *skb = idr_find(&rx->bufs_idr, ids[k]);
    spin_unlock_bh(&rx->idr_lock);
    if (!skb) { lx_log(6, "remote: buf %x not held", ids[k]); nw_rxh_print(ids[k], NULL); continue; }
    const u8 *d = skb->data;
    lx_log(6, "remote: buf %x paddr %llx data %p len %u", ids[k], (unsigned long long)ATH11K_SKB_RXCB(skb)->paddr, d, skb->len);
    if (k == 0) {  /* the buffer the firmware named, by its address: the same offset between data pointers and bus addresses */
      const void *named = d + ((long long)(((u64)nw_fwr_addr_hi << 32) | nw_fwr_addr) - (long long)ATH11K_SKB_RXCB(skb)->paddr);
      lx_log(6, "remote: named buffer data %p", named);
      nw_rxh_print(ids[k], named);
    }
    for (int o = 0; o < 0x80; o += 32) {
      u32 w[8]; memcpy(w, d + o, sizeof w);
      lx_log(6, "remote %x+%02x: %08x %08x %08x %08x %08x %08x %08x %08x", ids[k], o, w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7]);
    }
  } }
/* The firmware's frame inspection after a join (wal_rx_fill_remote_pkt copies every data frame out of host buffers for offload id 24, the
 * "vdev connecting" client of wlan_vdev.c, which should end once the peer is authorized): what ath11k believes, every 5 s. The copy
 * engine (CE8) itself cannot be watched: the host may not read CE6 or CE8 registers (platform.c:541 PCIE ACMT error at 0x1b8c404 in
 * ce1 and 0x1b90404 in ce2). */
void nw_wifi_peer_state(char *b, int n) {
  if (n) b[0] = 0;
  if (!g_hw || n <= 0) return;
  struct ath11k *ar = g_hw->priv; struct ath11k_vif *arvif; int at = 0;
  list_for_each_entry(arvif, &ar->arvifs, list) {
    struct ath11k_peer *peer;
    spin_lock_bh(&ar->ab->base_lock);
    peer = ath11k_peer_find(ar->ab, arvif->vdev_id, arvif->bssid);
    const int auth = peer ? peer->is_authorized : -1;
    spin_unlock_bh(&ar->ab->base_lock);
    at += snprintf(b + at, n - at, "%svdev %u up %d bss peer auth %d", at ? "; " : "", arvif->vdev_id, arvif->is_up, auth);
    if (at >= n) break;
  } }
/* The WPSS died and its memory is about to be released and dumped (WpssProbe.cpp): no more copy-engine sends (ath11k_ce_send and the data
 * path's transmit refuse once CRASH_FLUSH is set), so nothing writes the chip's registers after the PAS shutdown. */
void nw_wifi_quiesce(void) {
  if (!g_hw) return;
  struct ath11k_base *ab = ((struct ath11k *)g_hw->priv)->ab;
  set_bit(ATH11K_FLAG_CRASH_FLUSH, &ab->dev_flags);
  nw_doze_forget();
}
void nw_wifi_htt_stats(int type) { (void)type; }
int nw_wifi_start(const struct lx_platform *p, const struct nw_board *b) {
  lx_plat = p; nw_board = b; ath11k_debug_mask = b->debug_mask; /* 0: info/warnings and counters only, no HTT/WMI debug formatting in normal traffic. */
  nw_wifi_buffer_pool_configure(1024 * 1024);
  lx_root_init(); nw_qrtr_init();
  int r = nw_mainline_init(); if (r) { lx_log(3, "wifi: mainline init failed"); goto fail; }
  r = lx_init_cfg80211_init(); if (r) { lx_log(3, "wifi: cfg80211 init failed"); goto fail; }
  cfg_started = true;
  r = lx_init_ieee80211_init(); if (r) { lx_log(3, "wifi: mac80211 init failed"); goto fail; }
  mac_started = true;
  nw_wifi_stats.stage = 1;
  lx_log(6, "wifi: probing ath11k_ahb");
  r = lx_register_ath11k_ahb_driver();
  if (r) goto fail;
  ahb_started = true; nw_wifi_stats.stage = 2; return 0;
fail:
  nw_wifi_stats.last_err = r; nw_wifi_stop(); lx_log(3, "wifi: driver start failed: %d", r); return r;
}
/* Returns nonzero while traffic moves (frames arrived or frames wait to be sent): the board then calls again at once instead of sleeping.
 * lx_pump's own result is no guide, every handler is offered a look on each call. */
int nw_wifi_step(void) {
  if (nw_doze_step(g_hw)) return 0;
  static unsigned last_frames; nw_wifi_control_poll(); lx_pump(); nw_mainline_run();
  static u64 next_signal;
  if (g_hw && lx_now_ms() >= next_signal) {
    next_signal = lx_now_ms() + 1000;
    link_refresh();
  }
  const unsigned f = nw_wifi_stats.frames; const int moved = f != last_frames; last_frames = f;
  return moved || nw_mainline_pending() || nw_wifi_control_pending() || lx_next_wait_ms(1000) == 0; }
void nw_wifi_stop(void) {
  nw_mainline_shutdown(); nw_wifi_control_shutdown();
  if (ahb_started) { lx_unregister_ath11k_ahb_driver(); ahb_started = false; }
  nw_wifi_qrtr_down();
  if (mac_started) { lx_exit_ieee80211_exit(); mac_started = false; }
  if (cfg_started) { lx_exit_cfg80211_exit(); cfg_started = false; }
  g_hw = NULL; nw_wifi_buffer_pool_configure(0);
}
