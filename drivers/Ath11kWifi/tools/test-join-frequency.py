#!/usr/bin/env python3
"""The channel a join scans first: a good 5 GHz access point before a stronger 2.4 GHz one, else the strongest."""
import shutil
import subprocess
import tempfile
from pathlib import Path
from source_fragments import function

root = Path(__file__).resolve().parents[1]
source = (root / "src/nw_mainline.c").read_text()
threshold = next(line for line in source.splitlines() if "JOIN_5GHZ_DBM =" in line)
code = r"""
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef uint8_t u8; typedef uint32_t u32;
#define ether_addr_equal(a, b) (!memcmp(a, b, 6))
struct nw_bss_info { uint8_t bssid[6]; uint8_t ssid_len; uint8_t ssid[32]; uint32_t freq_mhz; int8_t signal_dbm; };
static struct nw_bss_info bsses[8]; static unsigned bss_count;
static int join_waiting = 1; static struct { u8 ssid[32]; unsigned ssid_len; } status = { "home", 4 };
#define lx_shared_spin_lock(l) ((void)0)
#define lx_shared_spin_unlock(l) ((void)0)
""" + threshold + "\n" + function(source, "join_frequency") + "\n" + function(source, "nw_wifi_join_channels") + r"""
static void add(const char *ssid, u32 freq, int dbm) {
  struct nw_bss_info *b = &bsses[bss_count]; memset(b, 0, sizeof(*b)); b->bssid[5] = ++bss_count;
  b->ssid_len = strlen(ssid); memcpy(b->ssid, ssid, b->ssid_len); b->freq_mhz = freq; b->signal_dbm = dbm;
}
static int failed;
static void want(const char *what, const u8 *address, u32 expected) {
  u32 got = join_frequency((const u8 *)"home", 4, address);
  if (got != expected) { printf("FAIL: %s: %u MHz, want %u\n", what, got, expected); failed = 1; }
  bss_count = 0;
}
int main(void) {
  const u8 first[6] = {0, 0, 0, 0, 0, 1};
  want("not in the list", 0, 0);
  add("other", 5180, -30); add("home", 2412, -90); want("another network is never used", 0, 2412);
  add("home", 2412, -37); add("home", 5320, -70); want("good 5 GHz", 0, 5320);
  add("home", 5320, -72); add("home", 2412, -37); want("5 GHz at the limit, listed first", 0, 5320);
  add("home", 2412, -37); add("home", 5320, -73); want("weak 5 GHz", 0, 2412);
  add("home", 2412, -90); add("home", 5320, -80); want("both weak: the strongest", 0, 5320);
  add("home", 5180, -60); add("home", 5320, -50); want("strongest of two 5 GHz", 0, 5320);
  add("home", 2412, -37); add("home", 5320, -50); want("an asked access point is kept", first, 2412);
  add("home", 2412, -128); want("weakest possible signal", 0, 2412);
  u32 more[2] = {0};
#define OTHERS(what, n, a, b) do { memset(more, 0, sizeof(more)); unsigned got = nw_wifi_join_channels(5320, more, 2); \
  if (got != (n) || more[0] != (a) || more[1] != (b)) { printf("FAIL: %s: %u: %u %u\n", what, got, more[0], more[1]); failed = 1; } } while (0)
  add("home", 5320, -60); add("home", 2412, -37); add("other", 2437, -30); add("home", 2412, -50);
  OTHERS("the network's other channel, once", 1, 2412, 0);
  add("home", 5180, -60); add("home", 5500, -60); OTHERS("no more than asked for", 2, 2412, 5180);
  join_waiting = 0; OTHERS("no join: nothing", 0, 0, 0);
  if (!failed) puts("PASS: join channel choice");
  return failed;
}
"""
with tempfile.TemporaryDirectory() as directory:
    path = Path(directory) / "join.c"; path.write_text(code)
    subprocess.run([shutil.which("clang"), "-std=gnu11", "-Wall", "-Werror", "-fsanitize=undefined", str(path), "-o", str(path.with_suffix(""))], check=True)
    raise SystemExit(subprocess.run([str(path.with_suffix(""))]).returncode)
