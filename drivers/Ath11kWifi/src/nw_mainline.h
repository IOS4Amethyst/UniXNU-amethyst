/* XNU boundary around original mac80211, not a second station state machine. */
#ifndef NW_MAINLINE_H
#define NW_MAINLINE_H
struct ieee80211_hw;
void nw_wifi_hw_ready(struct ieee80211_hw *hw);
int nw_mainline_init(void);
void nw_mainline_run(void);
void nw_mainline_poll(void);
void nw_mainline_rate_update(const unsigned char *bssid, unsigned rate);
/* Nonzero when the generation, width, streams or the first known rate of the link changed. */
int nw_mainline_link_update(const unsigned char *bssid, unsigned phy, unsigned width_mhz, unsigned nss, unsigned rate);
void nw_mainline_signal_update(const unsigned char *bssid, int signal);
void nw_mainline_shutdown(void);
int nw_mainline_pending(void);
/* Nonzero while a scan, join, disconnect or radio change is asked for or under way. */
int nw_mainline_requested(void);
/* Frames sent, and received for this station alone (no broadcast or multicast). */
extern volatile unsigned nw_mainline_traffic;
/* The IPv4 address our own frames came from last; 0 when none was seen. */
int nw_mainline_ipv4(unsigned char out[4]);
/* src/nw_doze.c: not NW_DOZE_AWAKE while the chip must be left alone. */
extern volatile unsigned nw_doze_state;
int nw_doze_step(struct ieee80211_hw *hw);
int nw_doze_blocks_wait(void);
void nw_doze_vectors(unsigned bits);
void nw_doze_delivery(int on);
void nw_doze_forget(void);
/* Nonzero from a join request until the link is up, refused or timed out: ath11k starts no country scan meanwhile. */
int nw_mainline_joining(void);
/* The channels besides `asked` where the network being joined was last heard; 0 when no join waits. */
unsigned nw_wifi_join_channels(unsigned asked, unsigned *channels, unsigned limit);
unsigned nw_rx_backlog(void);
unsigned nw_rx_dropped(void);
#endif
