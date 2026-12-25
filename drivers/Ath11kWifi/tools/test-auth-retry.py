#!/usr/bin/env python3
"""Run the prepared ieee80211_sta_work: unacknowledged authentication frames are repeated more than a beacon interval apart."""
import json
import subprocess
from pathlib import Path
from source_fragments import function

root = Path(__file__).resolve().parents[1]
out = root / "out/auth-retry-test"
out.mkdir(parents=True, exist_ok=True)
for _ in range(2):  # the second run replaces the generated copy
    subprocess.run(["python3", str(root / "tools/prepare-mac80211.py")], check=True, stdout=subprocess.DEVNULL)
assert json.loads((root / "out/mac80211/source.json").read_text())["changed"] == ["mlme.c"]
body = function((root / "out/mac80211/mlme.c").read_text(), "ieee80211_sta_work")
body = body[:body.index("} else if (ifmgd->assoc_data &&")] + "}\n\t}\n" + body[body.index("\n\tif (ifmgd->auth_data && ifmgd->auth_data->timeout_started"):]
cut = body.index("\t\trun_again(sdata, ifmgd->auth_data->timeout);\n", body.index("} else if (ifmgd->auth_data && ifmgd->auth_data->timeout_started)"))
body = body[:cut] + "\t\trun_again(sdata, ifmgd->auth_data->timeout);\n}\n"
harness = r"""
#include <stdio.h>
#include <string.h>
#include <stdbool.h>
#define ETH_ALEN 6
typedef unsigned char u8; typedef unsigned short __le16;
struct chan { unsigned center_freq; }; struct bss { struct chan *channel; int signal; };
struct auth { int tries, algorithm, done, waiting, timeout_started; unsigned long timeout; struct bss *bss; u8 ap_addr[6]; };
struct ieee80211_if_managed { int status_received, status_acked; __le16 status_fc; struct auth *auth_data; };
struct wiphy_; struct ieee80211_local { struct { struct wiphy_ *wiphy; } hw; };
struct ieee80211_sub_if_data { struct ieee80211_local *local; struct { struct ieee80211_if_managed mgd; } u; void *dev; };
struct ieee80211_event { int type; union { struct { int data, status; } mlme; } u; };
enum { WLAN_AUTH_SAE = 3, MLME_EVENT, AUTH_EVENT, MLME_TIMEOUT };
#define HZ 1000
#define IEEE80211_AUTH_TIMEOUT_SAE (HZ * 2)
#define IEEE80211_AUTH_TIMEOUT_SHORT (HZ / 10)
#define msecs_to_jiffies(m) (m)
#define time_after(a, b) ((long)((b) - (a)) < 0)
#define lockdep_assert_wiphy(w) ((void)0)
#define ieee80211_is_auth(fc) 1
#define sdata_info(s, ...) ((void)(s))
#define run_again(s, t) ((void)(t))
#define cfg80211_auth_timeout(d, a) ((void)(d))
#define drv_event_callback(l, s, e) ((void)(e))
static unsigned long jiffies = 5000, sent[8]; static int sends, dead;
static void ieee80211_destroy_auth_data(struct ieee80211_sub_if_data *s, int ok) { (void)ok; dead = 1; s->u.mgd.auth_data = 0; }
static int ieee80211_auth(struct ieee80211_sub_if_data *s) {
  struct auth *a = s->u.mgd.auth_data;
  if (++a->tries > 3) return -1;
  sent[sends++] = jiffies; a->timeout = jiffies + 500; return 0; }
"""
main = r"""
int main(void) {
  struct chan c = { 5320 }; struct bss b = { &c, -5000 }; struct auth a = { .bss = &b }; struct ieee80211_local l = {0};
  struct ieee80211_sub_if_data s = { .local = &l, .u.mgd.auth_data = &a };
  ieee80211_auth(&s);
  for (int ms = 0; ms < 2000 && !dead; ms++, jiffies++) {
    if (sends && jiffies == sent[sends - 1] + 2) s.u.mgd.status_received = 1;
    ieee80211_sta_work(&s);
  }
  printf("sends %d, gaps %lu %lu ms, ended after %lu ms\n", sends, sent[1] - sent[0], sent[2] - sent[1], jiffies - sent[0]);
  return !(sends == 3 && dead && sent[1] - sent[0] > 102 && sent[2] - sent[1] > 102 && jiffies - sent[0] < 500);
}
"""
def run(name, text):
    (out / f"{name}.c").write_text(harness + text + main)
    subprocess.run(["clang", "-std=gnu11", "-w", str(out / f"{name}.c"), "-o", str(out / name)], check=True)
    result = subprocess.run([str(out / name)], capture_output=True, text=True, timeout=10)
    print(name, result.stdout, end="")
    return result.returncode
if run("spaced", body): raise SystemExit("FAIL")
fixed = "jiffies + msecs_to_jiffies(110)"
assert body.count(fixed) == 1
if not run("before", body.replace(fixed, "jiffies - 1")): raise SystemExit("FAIL: the test passes without the fix")
print("PASS")
