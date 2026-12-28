#!/usr/bin/env python3
"""A join's first scan that ends at once is run once more, quietly; every other scan's end reaches the supplicant."""
import re
import subprocess
import tempfile
from pathlib import Path
from source_fragments import function

root = Path(__file__).resolve().parents[1]
source = (root / "src/nw_cfg80211_control.c").read_text()
head = source[source.index("enum { SCAN_EMPTY_MS"):source.index("static int scan(struct cfg80211_registered_device")]
code = r"""
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef uint8_t u8; typedef uint64_t u64;
#define kfree free
#define EINVAL 22
#define lx_log(...) ((void)0)
struct cfg80211_registered_device { int x; };
struct nw_control_view { int ok; };
static u64 now = 1000, scan_started_ms; static int starts, fails, live; static bool quiet, decode_fails;
static u64 lx_now_ms(void) { return now; }
static void msleep(unsigned ms) { now += ms; }
static int nw_control_decode(const void *b, size_t n, struct nw_control_view *v) { v->ok = n == 5 && !memcmp(b, "scan", 5); return decode_fails || !v->ok; }
static int scan(struct cfg80211_registered_device *r, const struct nw_control_view *v);
""" + head + function(source, "scan_once_more") + r"""
static int scan(struct cfg80211_registered_device *r, const struct nw_control_view *v) {
  (void)r; if (!v->ok) abort(); if (fails) return -16; starts++; quiet = join_scan_again; scan_started_ms = now; return 0; }
static int bad;
static void begin(bool join) { join_scan_forget(); if (join) { join_scan = (u8 *)strdup("scan"); join_scan_length = 5; } starts = fails = 0; quiet = decode_fails = false; scan_started_ms = now; }
static void want(const char *what, bool again, int count, u64 took, int status) {
  now += took; struct cfg80211_registered_device r; const bool got = scan_once_more(&r, status);
  if (got != again || starts != count || (again && !quiet) || join_scan || join_scan_again) { printf("FAIL: %s: %d, %d starts\n", what, got, starts); bad = 1; } }
int main(void) {
  begin(true); want("9 ms and nothing: again", true, 1, 9, 0); want("the second one ends at once too: told, no third", false, 1, 9, 0);
  begin(true); want("a real one-channel scan", false, 0, 87, 0);
  begin(true); want("an aborted one", false, 0, 9, 1);
  begin(false); want("not a join's scan", false, 0, 9, 0);
  begin(true); fails = 1; want("the driver is busy: the end is told", false, 0, 9, 0);
  begin(true); decode_fails = true; want("an unreadable copy: the end is told", false, 0, 9, 0);
  (void)live; if (!bad) puts("PASS"); return bad; }
"""
with tempfile.TemporaryDirectory() as work:
    path = Path(work) / "t.c"
    path.write_text(code)
    subprocess.run(["clang", "-std=gnu11", "-Wall", "-Wno-unused-function", "-fsanitize=address,undefined", str(path), "-o", str(path.with_suffix(""))], check=True)
    raise SystemExit(subprocess.run([str(path.with_suffix(""))]).returncode)
