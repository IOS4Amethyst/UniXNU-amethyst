#!/usr/bin/env python3
"""Host test for the [aes] rows of package/BootLog.c and their SoftwareAES counters.

Execs the production [aes] block (from its comment to the [screen] row) and the production
put() with clang ASan/UBSan against stand-ins for the NativeAES counters, and checks:

  - the three rows are written, in order, when amethyst_aes_state is linked;
  - every NativeAES symbol the rows read is declared __attribute__((weak_import)) on its
    own line in BootLog.c, so the source-storage weak_defaults (build-sheng-source-storage.py)
    and gen-standins.py give it a zero definition when SoftwareAES is not linked;
  - a nonzero counter lands in its own field, 64-bit sizes (bytes, ticks) included;
  - the longest 64-bit values fit the row buffer without truncation;
  - the [aes], [aes keys] and [aes unsupported] tags are system rows (no group list entry).

No build of anything else, no phone.
"""
import re
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
bootlog = (ROOT / 'package/BootLog.c').read_text()

block_start = bootlog.index('  // [aes]: the software AES accelerator')
block_end = bootlog.index('  // [screen]: 1 while the panel sleeps')
BLOCK = bootlog[block_start:block_end]

put_start = bootlog.index('static size_t put(char *out')
put_end = bootlog.index('\n}\n', put_start) + 3
PUT = bootlog[put_start:put_end]

# --- static checks ----------------------------------------------------------------------------
weak = re.findall(r'^extern\s+volatile\s+uint(?:32|64)_t\s+(\w+)\s+__attribute__\(\(weak_import\)\);\s*$',
                  bootlog, re.M)
# The old two-declarator line does not survive weak_defaults' single-line rule; it must stay gone.
assert 'native_aes_completed __attribute__((weak_import)),' not in bootlog
symbols = sorted(set(re.findall(r'native_aes_\w+', BLOCK)))
assert len(symbols) == 14, symbols
for name in symbols:
    assert name in weak, f'{name} read by the [aes] rows is not a single-line weak import'

# The tag groups: an unknown tag falls through to LogSys, so no group list should list the [aes] tags.
log_tags = bootlog[bootlog.index('log_tags[] = {'):]
log_tags = log_tags[:log_tags.index('};')]
for tag in ('aes', 'aes keys', 'aes unsupported'):
    assert f'"{tag}"' not in log_tags, f'{tag} should stay a system row'

fmts = re.findall(r'snprintf\(row, sizeof row, "([^"]*)"', BLOCK)
assert len(fmts) == 3
bufs = re.findall(r'char row\[(\d+)\]', BLOCK)
assert len(bufs) == 1, bufs
worst = max(len(f) - len(re.findall(r'%[a-z]+', f)) + 2 * len(re.findall(r'%d', f)) + 20 * len(re.findall(r'%llu', f)) for f in fmts) + 1
assert int(bufs[0]) >= worst, (bufs[0], worst)
assert BLOCK.count('at = put(out, at, cap, row, sizeof row);') == 3

# --- the executable -----------------------------------------------------------------------------
TEMPLATE = r'''#define _GNU_SOURCE
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
@PUT@
volatile int amethyst_aes_state;
volatile uint32_t native_aes_completed, native_aes_refused_queries, native_aes_key_queries;
volatile uint32_t native_aes_last_refused_query, native_aes_unsupported_key;
volatile uint32_t native_aes_last_unsupported_selector, native_aes_last_unsupported_bits;
volatile uint32_t native_aes_bad_requests, native_aes_fairplay_key_uses, native_aes_fairplay_89c_uses;
volatile uint32_t native_aes_nonce_key_uses, native_aes_local_hw_key_uses;
volatile uint64_t native_aes_bytes, native_aes_ticks;

/* The production rows block. In the real build the counters are weak imports whose address is NULL
   when SoftwareAES is not linked, so -Waddress / -Wpointer-bool-conversion are off here as they are
   for the kernel's weak linked globals. */
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Waddress"
#pragma clang diagnostic ignored "-Wpointer-bool-conversion"
static void aes_rows(char *out, size_t cap) {
  size_t at = 0;
@ROWS@
}
#pragma clang diagnostic pop

static char text[4096];

static void reset(void) {
  memset(text, 0, sizeof text);
  amethyst_aes_state = 1;
  native_aes_completed = native_aes_refused_queries = native_aes_key_queries = 0;
  native_aes_last_refused_query = native_aes_unsupported_key = 0;
  native_aes_last_unsupported_selector = native_aes_last_unsupported_bits = 0;
  native_aes_bad_requests = native_aes_fairplay_key_uses = native_aes_fairplay_89c_uses = 0;
  native_aes_nonce_key_uses = native_aes_local_hw_key_uses = 0;
  native_aes_bytes = native_aes_ticks = 0;
}

int main(void) {
  /* 1. st=1, zero counters: three rows in order. */
  reset(); aes_rows(text, sizeof text);
  assert(strstr(text, "[aes] st=1 done=0 bytes=0 ticks=0 refused=0 lastrefused=0\n"));
  assert(strstr(text, "[aes keys] fp=0/89c=0 nonce=0 local=0 queries=0 bad=0\n"));
  assert(strstr(text, "[aes unsupported] n=0 last=0 bits=0\n"));
  assert(strstr(text, "[aes]") < strstr(text, "[aes keys]"));
  assert(strstr(text, "[aes keys]") < strstr(text, "[aes unsupported]"));

  /* 2. a negative state still prints the rows: the [aes] row is the whole story. */
  reset(); amethyst_aes_state = -4; aes_rows(text, sizeof text);
  assert(strstr(text, "[aes] st=-4 done=0"));

  /* 3. nonzero counters land in their own fields. */
  reset();
  native_aes_completed = 7; native_aes_bytes = 4096ull * 3; native_aes_ticks = 0x123456789abcull;
  native_aes_refused_queries = 5; native_aes_last_refused_query = 0x8a1;
  native_aes_key_queries = 9; native_aes_bad_requests = 2;
  native_aes_fairplay_key_uses = 1; native_aes_fairplay_89c_uses = 2; native_aes_nonce_key_uses = 3;
  native_aes_local_hw_key_uses = 4; native_aes_unsupported_key = 6;
  native_aes_last_unsupported_selector = 0x899; native_aes_last_unsupported_bits = 256;
  aes_rows(text, sizeof text);
  assert(strstr(text, "[aes] st=1 done=7 bytes=12288 ticks=20015998343868 refused=5 lastrefused=2209\n"));
  assert(strstr(text, "[aes keys] fp=1/89c=2 nonce=3 local=4 queries=9 bad=2\n"));
  assert(strstr(text, "[aes unsupported] n=6 last=2201 bits=256\n"));

  /* 4. the 64-bit maxima fit: bytes and ticks are 20 digits each. */
  reset();
  native_aes_bytes = UINT64_MAX; native_aes_ticks = UINT64_MAX;
  native_aes_completed = UINT32_MAX; native_aes_refused_queries = UINT32_MAX;
  native_aes_last_refused_query = UINT32_MAX;
  native_aes_fairplay_key_uses = native_aes_fairplay_89c_uses = UINT32_MAX;
  native_aes_nonce_key_uses = native_aes_local_hw_key_uses = UINT32_MAX;
  native_aes_key_queries = native_aes_bad_requests = UINT32_MAX;
  native_aes_unsupported_key = native_aes_last_unsupported_selector = UINT32_MAX;
  native_aes_last_unsupported_bits = UINT32_MAX;
  aes_rows(text, sizeof text);
  assert(strstr(text, "[aes] st=1 done=4294967295 bytes=18446744073709551615 ticks=18446744073709551615 refused=4294967295 lastrefused=4294967295\n"));
  assert(strstr(text, "[aes keys] fp=4294967295/89c=4294967295 nonce=4294967295 local=4294967295 queries=4294967295 bad=4294967295\n"));
  assert(strstr(text, "[aes unsupported] n=4294967295 last=4294967295 bits=4294967295\n"));
  return 0;
}
'''

final = TEMPLATE.replace('@PUT@', PUT).replace('@ROWS@', BLOCK.replace('\n', '\n  '))

with tempfile.TemporaryDirectory(prefix='bootlog-aes-') as directory:
    out = Path(directory)
    (out / 'test.c').write_text(final)
    subprocess.run(['clang', '-std=c11', '-Wall', '-Wextra', '-Werror', '-O1', '-g',
                    '-fsanitize=address,undefined', str(out / 'test.c'), '-o', str(out / 'test')],
                   check=True, timeout=60)
    subprocess.run([str(out / 'test')], check=True, timeout=20)
print('PASS: [aes] rows read the 14 single-line weak NativeAES counters, three system rows, no truncation')
