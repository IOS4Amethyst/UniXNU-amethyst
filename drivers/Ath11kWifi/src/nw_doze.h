/* When the station may doze (WoW: the host leaves the chip alone and the firmware may let the WPSS sleep), as plain rules for the host test. */
#ifndef NW_DOZE_H
#define NW_DOZE_H
enum { NW_DOZE_AWAKE, NW_DOZE_CHANGING, NW_DOZE_ASLEEP };
enum { NW_DOZE_STAY, NW_DOZE_CHIP, NW_DOZE_SEND, NW_DOZE_CONTROL, NW_DOZE_UNWANTED, NW_DOZE_REQUEST, NW_DOZE_LINK };
#define NW_DOZE_HOLD_MIN 3000u     /* this long without a frame of our own before a doze */
#define NW_DOZE_HOLD_MAX 60000u
#define NW_DOZE_FAILURES 3
#define NW_DOZE_ASK_AGAIN 5000u    /* the chip did not answer the wake message: this long until the next one */
/* Why a dozing station has to wake; NW_DOZE_STAY: it does not. */
static inline int nw_doze_reason(int wanted, int linked, unsigned vectors, int sending, int control, int request) {
  return vectors ? NW_DOZE_CHIP : sending ? NW_DOZE_SEND : control ? NW_DOZE_CONTROL : request ? NW_DOZE_REQUEST : !wanted ? NW_DOZE_UNWANTED :
    !linked ? NW_DOZE_LINK : NW_DOZE_STAY; }
/* A doze shorter than the quiet time before it did not pay: wait twice as long next time. A long one starts over. */
static inline unsigned nw_doze_next_hold(unsigned hold, unsigned long long slept_ms) {
  if (slept_ms >= 4ull * hold) return NW_DOZE_HOLD_MIN;
  if (slept_ms >= hold) return hold;
  return hold * 2 > NW_DOZE_HOLD_MAX ? NW_DOZE_HOLD_MAX : hold * 2; }
/* The IPv4 address a frame of ours is sent from (host order bytes as on the wire in out[4]); 0 when it names none. */
static inline int nw_doze_source_ipv4(const unsigned char *f, unsigned long n, unsigned char out[4]) {
  unsigned at;
  if (n >= 42 && f[12] == 0x08 && f[13] == 0x06) at = 28;          /* ARP: sender protocol address */
  else if (n >= 34 && f[12] == 0x08 && f[13] == 0x00) at = 26;     /* IPv4: source */
  else return 0;
  if (!f[at] || f[at] == 127 || f[at] >= 224) return 0;
  for (int i = 0; i < 4; i++) out[i] = f[at + i];
  return 1; }
#endif
