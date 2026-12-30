/* src/nw_doze.c against a pretend chip: gcc -I<stubs> with the module's headers replaced (scripts/check-amethyst-doze.sh). */
#include "stub.h"
#include "../src/nw_doze.c"
#include <stdio.h>
volatile unsigned nw_doze_state, nw_mainline_traffic; volatile int nw_wifi_power_save_result[3];
static u64 now = 1000; static unsigned coming, sending, control, request, up = 1, busy, raised, suspends, resumes, recovers, polls; static int suspend_error, resume_error, have_ip = 1;
static struct ath11k_base base; static struct ath11k radio = { .ab = &base }; static struct ieee80211_hw hw = { &radio };
static struct vif vif = { { 2, 3, 4, 5, 6, 7 } }; static struct ath11k_vif arvif = { .vif = &vif, .vdev_type = WMI_VDEV_TYPE_STA, .is_up = 1 };
static int held, silent, wakes_itself;
void lx_irq_hold(int on) { held = on; } int lx_irq_held(void) { return held; }
u64 lx_now_ms(void) { return now; } unsigned lx_next_wait_ms(unsigned m) { return busy ? 0 : m; }
void lx_irq_raise_all(void) { assert(nw_doze_state == NW_DOZE_AWAKE && !held); raised++; }
static void poll(void) { polls++; wakes_itself = coming != 0; if (coming) { nw_doze_vectors(coming); coming = 0; } }
static struct lx_platform platform = { .poll = poll }; const struct lx_platform *lx_plat = &platform;
void nw_wifi_status_get(struct nw_wifi_status *s) { s->state = up ? NW_STA_UP : NW_STA_IDLE; }
int nw_mainline_pending(void) { return sending; } int nw_wifi_control_pending(void) { return control; } int nw_mainline_requested(void) { return request; }
int nw_mainline_ipv4(u8 o[4]) { if (have_ip) memcpy(o, "\xc0\xa8\x01\x07", 4); return have_ip; }
int ath11k_wow_op_suspend(struct ieee80211_hw *h, struct cfg80211_wowlan *w) {
  assert(h == &hw && nw_doze_state == NW_DOZE_CHANGING && w->disconnect && w->n_patterns == 3 && !memcmp(w->patterns[0].pattern, vif.addr, 6) && *w->patterns[0].mask == 0x3f);
  assert(arvif.arp_ns_offload.ipv4_count == 1 && !memcmp(arvif.arp_ns_offload.ipv4_addr[0], "\xc0\xa8\x01\x07", 4)); suspends++; now += 30; return suspend_error; }
int ath11k_wow_op_resume(struct ieee80211_hw *h) { assert(h == &hw && nw_doze_state == NW_DOZE_CHANGING); resumes++; now += 20;
  assert(held == !wakes_itself); if (silent) return 1; held = 0; return resume_error; }   /* the shim ends the hold at the chip's interrupt */
int nw_wow_recover(struct ath11k *ar) { assert(!held && ar == &radio && nw_doze_state == NW_DOZE_CHANGING); recovers++; return 0; }
static void quiet(unsigned ms) { nw_doze_step(&hw); now += ms; }
int main(void) {
  unsigned char ip[4]; unsigned char f[60] = { 0 };
  f[12] = 8; f[13] = 6; f[28] = 10; f[31] = 9; assert(nw_doze_source_ipv4(f, 42, ip) && ip[0] == 10 && ip[3] == 9 && !nw_doze_source_ipv4(f, 41, ip));
  f[13] = 0; assert(!nw_doze_source_ipv4(f, 60, ip)); f[26] = 192; assert(nw_doze_source_ipv4(f, 34, ip) && ip[0] == 192); f[12] = 0x86; f[13] = 0xdd; assert(!nw_doze_source_ipv4(f, 60, ip));
  assert(nw_doze_next_hold(3000, 100) == 6000 && nw_doze_next_hold(60000, 1) == 60000 && nw_doze_next_hold(6000, 7000) == 6000 && nw_doze_next_hold(48000, 200000) == 3000);
  radio.state = ATH11K_STATE_ON; radio.wow.max_num_patterns = 22; base.wmi_ab.wlan_resource_config.rx_decap_mode = ATH11K_HW_TXRX_NATIVE_WIFI; radio.arvifs = &arvif;
  /* not asked, not delivered, no power saving */
  quiet(9000); assert(!nw_doze_step(&hw) && !suspends); nw_wifi_doze(1); assert(!nw_doze_step(&hw) && nw_wifi_doze_result[0] == -1);
  nw_doze_delivery(1); assert(!nw_doze_step(&hw) && nw_wifi_doze_result[0] == -3); nw_wifi_power_save_result[0] = 1;
  have_ip = 0; assert(!nw_doze_step(&hw) && nw_wifi_doze_result[0] == -8 && !suspends); have_ip = 1;
  nw_mainline_traffic++; assert(!nw_doze_step(&hw) && !suspends); now += 2999; assert(!nw_doze_step(&hw)); now += 1;
  busy = 1; assert(!nw_doze_step(&hw)); busy = 0; sending = 1; assert(!nw_doze_step(&hw)); sending = 0; assert(!suspends);
  assert(nw_doze_step(&hw) && suspends == 1 && nw_doze_state == NW_DOZE_ASLEEP && !nw_doze_blocks_wait());
  now += 20000; assert(nw_doze_step(&hw) && !resumes && polls == 1);
  coming = 4; assert(!nw_doze_step(&hw) && resumes == 1 && raised == 1 && nw_doze_state == NW_DOZE_AWAKE && nw_wifi_doze_result[4] == NW_DOZE_CHIP && nw_wifi_doze_result[5] == 20 && hold == 3000);
  /* each other reason */
  unsigned *why[] = { &sending, &control, &request }; const int code[] = { NW_DOZE_SEND, NW_DOZE_CONTROL, NW_DOZE_REQUEST };
  for (int i = 0; i < 3; i++) { quiet(hold); assert(nw_doze_step(&hw)); now += 60000; *why[i] = 1; assert(nw_doze_blocks_wait() && !nw_doze_step(&hw) && nw_wifi_doze_result[4] == code[i]); *why[i] = 0; }
  quiet(hold); assert(nw_doze_step(&hw)); now += 60000; nw_wifi_doze(0); assert(!nw_doze_step(&hw) && nw_wifi_doze_result[4] == NW_DOZE_UNWANTED); nw_wifi_doze(1);
  quiet(hold); assert(nw_doze_step(&hw)); now += 60000; up = 0; assert(!nw_doze_step(&hw) && nw_wifi_doze_result[4] == NW_DOZE_LINK); up = 1;
  /* a network that keeps waking it is left alone longer and longer */
  for (int i = 0; i < 6; i++) { const unsigned h = hold; quiet(h); assert(nw_doze_step(&hw)); now += 10; coming = 1; assert(!nw_doze_step(&hw) && hold == (h * 2 > 60000 ? 60000 : h * 2)); }
  /* the WPSS dies asleep: nothing touches it */
  quiet(hold); assert(nw_doze_step(&hw)); const unsigned r = resumes, e = suspends; base.dev_flags = 1ul << ATH11K_FLAG_CRASH_FLUSH; nw_doze_forget();
  assert(nw_doze_state == NW_DOZE_AWAKE); quiet(hold); assert(!nw_doze_step(&hw) && resumes == r && suspends == e && nw_wifi_doze_result[0] == -4); base.dev_flags = 0;
  /* the chip does not answer: nothing touched or undone, asked again after a while, and its own interrupt ends it at once */
  { const unsigned r0 = resumes, u0 = recovers, a0 = raised; quiet(hold); assert(nw_doze_step(&hw) && held); now += 60000; silent = 1; sending = 1;
    assert(nw_doze_step(&hw) && resumes == r0 + 1 && held && nw_doze_state == NW_DOZE_ASLEEP && radio.state == ATH11K_STATE_ON && !nw_doze_blocks_wait());
    assert(nw_doze_step(&hw) && resumes == r0 + 1); now += NW_DOZE_ASK_AGAIN; assert(nw_doze_blocks_wait() && nw_doze_step(&hw) && resumes == r0 + 2 && recovers == u0 && raised == a0);
    silent = 0; coming = 4; assert(!nw_doze_step(&hw) && !held && nw_doze_state == NW_DOZE_AWAKE && recovers == u0 && raised == a0 + 1); sending = 0; nw_wifi_doze_result[3] = 0; }
  /* failures: undone, and after three it stays awake for the rest of the boot */
  resume_error = -110; quiet(hold); assert(nw_doze_step(&hw)); coming = 1; assert(!nw_doze_step(&hw) && recovers == 1 && nw_doze_state == NW_DOZE_AWAKE); resume_error = 0;
  suspend_error = 1; for (int i = 0; i < 2; i++) { quiet(hold); assert(!nw_doze_step(&hw) && nw_doze_state == NW_DOZE_AWAKE); } assert(recovers == 3); suspend_error = 0;
  const unsigned s = suspends; quiet(600000); assert(!nw_doze_step(&hw) && suspends == s && nw_wifi_doze_result[0] == -2);
  puts("PASS: doze_test"); return 0; }
