#!/usr/bin/env python3
"""Run WifiNet.cpp's scan result, current network and signal bounds replies on the PC (what the daemon needs to join a saved network by
itself), and AsteroidsWifi.cpp's choice of board data and region file. Adapted from UniXNU-uke's check-uke-wifi-scan-result.py and check-uke-wifi-rssi-bounds.py."""
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
source = (ROOT / 'package/wifi/WifiNet.cpp').read_text()


def section(start, end):
    assert source.count(start) == 1, start
    return start + source.split(start, 1)[1].split(end, 1)[0]


harness = r'''
#include <cassert>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include "nw_abi.h"
#include "WifiScanResult.h"
using user_addr_t = uintptr_t;
using channel = sheng_wifi_channel;
using scan_result = sheng_wifi_scan_result;
static uint64_t now = 100000000000ULL;
static uint64_t mach_continuous_time() { return now; }
static void absolutetime_to_nanoseconds(uint64_t value, uint64_t *out) { *out = value; }
static nw_bss_info bss;
extern "C" int nw_wifi_bss_count(void) { return 1; }
extern "C" int nw_wifi_bss_get(int index, nw_bss_info *out) { assert(index == 0); *out = bss; return 0; }
static unsigned gScanCursor, gResultsShown;
enum { kScanResult = 11, kCurrentNetwork = 103, kRssiBounds = 106 };
struct apple80211req { uint32_t req_len, req_kernel; user_addr_t req_data; };
static void log(int, const char *, ...) {}
static int copyout(const void *src, user_addr_t dst, size_t n) { memcpy(reinterpret_cast<void *>(dst), src, n); return 0; }
''' + section('void fill_channel(', '// A get that gives no buffer') + r'''
int reply(int type, apple80211req &rq, const nw_wifi_status &st) {
  struct { scan_result res; } out{};
  switch (type) {
''' + section('  case kRssiBounds: {', '  case kRssi: case kNoise:') + section('  case kScanResult: {', '  default: return EOPNOTSUPP;') + r'''
  default: return EOPNOTSUPP; }
}
int main() {
  unsigned checks = 0;
  bss.freq_mhz = 5320; bss.signal_dbm = -20; bss.age_ms = 200; bss.ssid_len = 4; memcpy(bss.ssid, "test", 4); bss.bssid[0] = 2;
  bss.ie_len = sizeof bss.ie; for (unsigned i = 0; i < sizeof bss.ie; ++i) bss.ie[i] = static_cast<uint8_t>(i);
  nw_wifi_status st{}; st.state = NW_STA_UP; st.signal_dbm = -25; memcpy(st.bssid, bss.bssid, 6);
  for (uint32_t kernel : {0u, 1u}) for (int type : {kScanResult, kCurrentNetwork}) for (uint32_t length : {0x8cu, 0x100u, 1164u, 2280u, 2296u}) {
    uint8_t wire[2304]; memset(wire, 0xa5, sizeof wire); apple80211req rq{length, kernel, reinterpret_cast<user_addr_t>(wire)}; gScanCursor = 0;
    assert(reply(type, rq, st) == 0);
    const uint32_t given = length < 2280 ? length : 2280; scan_result got{}; memcpy(&got, wire, given);
    assert(got.version == 1 && got.ch.channel == 64 && got.ssid_length == 4 && !memcmp(got.ssid, "test", 4) && !memcmp(got.bssid, bss.bssid, 6));
    assert(got.age_ms == 200 && got.rssi == (type == kCurrentNetwork ? -25 : -20));
    const uint32_t room = given - 0x8c; assert(got.elements_length == (room < sizeof bss.ie ? room : sizeof bss.ie));
    assert(!memcmp(got.elements, bss.ie, got.elements_length));
    if (given == 2280) { uint64_t stamp; memcpy(&stamp, wire + 0x8d0, 8); assert(stamp == now - 200000000ULL); }
    for (unsigned i = given; i < sizeof wire; ++i) assert(wire[i] == 0xa5);
    ++checks;
  }
  uint8_t wire[2280]; apple80211req rq{sizeof wire, 0, reinterpret_cast<user_addr_t>(wire)};
  gScanCursor = 1; assert(reply(kScanResult, rq, st) == EIO && gScanCursor == 0); ++checks;   // after the last record
  bss.age_ms = 200000; assert(reply(kScanResult, rq, st) == 0); uint64_t stamp; memcpy(&stamp, wire + 0x8d0, 8); assert(stamp == 0); ++checks;
  st.state = NW_STA_IDLE; assert(reply(kCurrentNetwork, rq, st) == ENOENT); ++checks;
  memset(wire, 0xa5, sizeof wire); assert(reply(kRssiBounds, rq, st) == 0);   // also when not joined
  int32_t b[4]; memcpy(b, wire, 16); assert(b[0] == 1 && b[1] == -127 && b[2] == 0 && b[3] == -80 && wire[16] == 0xa5); ++checks;
  rq.req_len = 15; assert(reply(kRssiBounds, rq, st) == EINVAL); ++checks;
  printf("PASS: %u Wi-Fi scan result and signal bounds checks\n", checks);
}
'''
with tempfile.TemporaryDirectory() as tmp:
    path = Path(tmp)
    (path / 'wifi.cpp').write_text(harness)
    subprocess.run(['c++', '-std=c++17', '-Wall', '-Wextra', '-Werror', '-O1', '-g', '-fsanitize=address,undefined',
                    '-I', str(ROOT / 'package/wifi'), '-I', str(ROOT / 'drivers/Ath11kWifi/include'), str(path / 'wifi.cpp'), '-o', str(path / 'wifi')],
                   check=True)
    subprocess.run([str(path / 'wifi')], check=True)

# The firmware file choice (pFwGet), with only the add-on's names behind it: the stock rule first, the generic files when those are missing.
source = (ROOT / 'package/wifi/AsteroidsWifi.cpp').read_text()
begin, end = '// Firmware files by name, each read once', '// What the CPU really does with a mapping'
assert source.count(begin) == 1 and source.count(end) == 1
chooser = r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <set>
#include <string>
static std::set<std::string> addon; static std::string opened, argument;
static uint32_t native_wlan_stats[16];
static uint8_t blob[4];
#define logf(...) ((void)0)
static size_t copy_name(char *to, const char *from, size_t n) { snprintf(to, n, "%s", from); return strlen(from); }
#define strlcpy copy_name
static bool boardMac(uint8_t *) { return false; }
static bool PE_parse_boot_argn(const char *, char *to, size_t n) { if (argument.empty()) return false; snprintf(to, n, "%s", argument.c_str()); return true; }
static int asteroids_modem_file(const char *path, uint8_t **data, size_t *size) {
  const char *b = strrchr(path, '/'); b = b ? b + 1 : path; if (!addon.count(b)) return 2; opened = b; *data = blob; *size = sizeof blob; return 0; }
''' + source[source.index(begin):source.index(end)] + r'''
int readVfs(const char *, uint8_t **, size_t *) { return 2; }
static std::string ask(const char *name) {
  for (auto &f : gFw) f = FwCache{};
  opened = "none"; const uint8_t *d; size_t n; const int rc = pFwGet(name, &d, &n); assert((rc == 0) == (opened != "none")); return opened; }
int main() {
  addon = {"bdwlan.elf", "bdwlan.b05", "regdb.bin", "bd_o16u.elf", "bd_o16ugl.elf", "bd_o16uin.elf", "regdb_xiaomi.bin"};
  assert(ask("ath11k/WCN6750/hw1.0/bdwlan.bff") == "bd_o16ugl.elf"); assert(ask("bdwlan.b05") == "bdwlan.b05");
  assert(ask("regdb.bin") == "regdb_xiaomi.bin"); assert(ask("board.bin") == "bdwlan.elf"); assert(ask("board-2.bin") == "none");
  argument = "bd_o16uin.elf"; assert(ask("bdwlan.bff") == "bd_o16uin.elf"); argument = "";
  addon = {"bdwlan.elf", "regdb.bin"};   // an older add-on
  assert(ask("bdwlan.bff") == "none"); assert(ask("board.bin") == "bdwlan.elf"); assert(ask("regdb.bin") == "regdb.bin");
  puts("PASS: 9 Wi-Fi board data and region file checks");
}
'''
with tempfile.TemporaryDirectory() as tmp:
    path = Path(tmp)
    (path / 'files.cpp').write_text(chooser)
    subprocess.run(['c++', '-std=c++20', '-Wall', '-Wextra', '-Werror', '-O1', '-g', '-fsanitize=address,undefined', str(path / 'files.cpp'),
                    '-o', str(path / 'files')], check=True)
    subprocess.run([str(path / 'files')], check=True)
