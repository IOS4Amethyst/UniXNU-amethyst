#!/usr/bin/env python3
"""usage: stack-depth.py OBJDUMP OBJECT NAME-PART...   deepest stack use below each function whose name has NAME-PART (direct calls in one object)"""
import re, subprocess, sys
text = subprocess.run([sys.argv[1], '-dr', '--no-show-raw-insn', sys.argv[2]], capture_output=True, text=True, check=True).stdout
frame, calls, f = {}, {}, None
for l in text.splitlines():
    m = re.match(r'^[0-9a-f]+ <(.+)>:$', l)
    if m: f = m[1]; frame[f] = 0; calls[f] = set(); continue
    if not f: continue
    m = re.search(r'\tsub\s+sp, sp, #(0x[0-9a-f]+|\d+)(, lsl #12)?', l)
    if m: frame[f] += int(m[1], 0) << (12 if m[2] else 0)
    m = re.search(r'\tstp\s.*\[sp, #-(0x[0-9a-f]+|\d+)\]!', l)
    if m: frame[f] += int(m[1], 0)
    m = re.search(r'\tbl?\s+0x[0-9a-f]+ <([^+>]+)>', l)
    if m and m[1] != f: calls[f].add(m[1])
    m = re.search(r'ARM64_RELOC_BRANCH26\s+(\S+)', l)
    if m: calls[f].add(m[1])
def deep(f, seen=()):
    if f not in frame or f in seen: return 0, []
    best = max((deep(c, seen + (f,)) for c in calls[f]), key=lambda r: r[0], default=(0, []))
    return frame[f] + best[0], [(f, frame[f])] + best[1]
for f in frame:
    if any(p in f for p in sys.argv[3:]):
        n, path = deep(f); print(n, ' > '.join('%s:%d' % (re.sub(r'^__ZN?K?', '', a)[:52], b) for a, b in path))
