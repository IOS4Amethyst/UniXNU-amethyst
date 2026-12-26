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
/* Nonzero from a join request until the link is up, refused or timed out: ath11k starts no country scan meanwhile. */
int nw_mainline_joining(void);
/* The channels besides `asked` where the network being joined was last heard; 0 when no join waits. */
unsigned nw_wifi_join_channels(unsigned asked, unsigned *channels, unsigned limit);
unsigned nw_rx_backlog(void);
unsigned nw_rx_dropped(void);
#endif
