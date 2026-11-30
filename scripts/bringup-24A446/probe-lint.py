#!/usr/bin/env python3
"""Preflight check for bring-up probe caves: report overlaps before a hardware boot.

Each probe is a small Python script that patches a kernel cave region. Because every probe
hard-codes its own `CAVE`/`STASH`/`RENDER` addresses, it is entirely possible to enable two
probes that write the same bytes, or one whose emitted code runs past the free space it
assumed. Both happened during this bring-up and each cost a hardware boot to discover.

This tool reads the constants out of each probe (without executing it) and:
  * reports cave regions with the span each one claims, and flags overlaps;
  * flags two probes writing the same shared scratch slot (e.g. a STASH/RENDER in __DATA);
  * checks each cave's declared span against the kernel image, if one is supplied, so a
    cave that is only partly zero is caught here instead of on the device.

Usage:
    probe-lint.py <probe-dir> <probe.py> [<probe.py> ...] [--kernel <k.macho>]

Exit status is 0 when no overlap is found, 1 when it is, 2 on a usage error.
"""
import argparse
import re
import struct
import sys
from pathlib import Path

# Names that denote a writable/executable region a probe occupies. The value is the
# per-name span used when the probe does not state one explicitly.
REGION_NAMES = ('CAVE', 'STASH', 'RENDER', 'CALLSTASH', 'ENTRYSTASH', 'REC', 'EV')
DEFAULT_SPAN = 0x400
# How far apart the two full ranges of the object/SX reg space start; only used for the
# coarse span estimate when a probe has no explicit span assertion.
SPAN_HINTS = {
    'CAVE': 0x1000,
}

# Regions written by the build pipeline BEFORE any probe runs, so a probe must never use them.
# `patch-xnu-entry-probe-cave.py` is invoked with these bounds in build5.sh; a probe placed here
# fails its "cave not empty" assert at build time, which is exactly how this list was found.
PIPELINE_CAVES = [
    (0xfffffff00ab11700, 0xfffffff00ab13ff0, 'patch-xnu-entry-probe-cave (panic screen)'),
]
# Known-bad combinations we have not relocated yet. ceprobe's four caves (0xab13400..0xab13800)
# overlap the panic-screen cave and apply AFTER it, so `CEPROBE=1` silently clobbers the panic
# renderer. Kept here so the linter keeps reporting it; the fix is to move ceprobe's caves into
# the 0xab0d1e4 run, which no longer has room while excprobe is in use.
KNOWN_HAZARDS = [
    (0xfffffff00ab13400, 0xfffffff00ab13800, 'ceprobe.py'),
]


def read_regions(path):
    """Extract REGION = 0x... assignments. Values are hex literals at module scope."""
    regs = {}
    text = path.read_text(errors='replace')
    for name in REGION_NAMES:
        m = re.search(rf'^{name}\s*=\s*(0x[0-9a-fA-F]+)', text, re.M)
        if m:
            regs[name] = int(m.group(1), 16)
    # Some probes declare a tuple of (site, cave, ...) rather than a bare CAVE, e.g.
    # ceprobe.py's `IT=(site, 0xfffffff00ab13700, ...)`. Take the 2nd element of any such
    # tuple as that probe's cave so these are linted too.
    if 'CAVE' not in regs:
        tups = re.findall(r'^\w+\s*=\s*\(\s*0x[0-9a-fA-F]+\s*,\s*(0x[0-9a-fA-F]+)', text, re.M)
        if tups:
            vals = sorted(int(v, 16) for v in tups)
            regs['CAVE'] = vals[0]
            # span covers all tuple caves of this probe
            regs['_CAVE_SPAN'] = vals[-1] + 0x100 - vals[0]
    # An explicit span assertion, e.g. `CAVE_SPAN=0x700` or `4*len(code) <= 0x2800`.
    # If both appear, the smaller bounds the true usage.
    m = re.search(r'^CAVE_SPAN\s*=\s*(0x[0-9a-fA-F]+)', text, re.M)
    explicit = int(m.group(1), 16) if m else None
    m = re.search(r'4\s*\*\s*len\(code\)\s*<=\s*(0x[0-9a-fA-F]+)', text)
    seq_max = int(m.group(1), 16) if m else None
    if explicit is not None:
        regs['_CAVE_SPAN'] = explicit
    elif seq_max is not None:
        regs['_CAVE_SPAN'] = seq_max
    # tcfix.py / stackshift.py patch a tiny pad and own no cave; they simply have no
    # CAVE constant and so are not part of the overlap map.
    return regs


def segments(kernel):
    d = kernel.read_bytes()
    n = struct.unpack_from('<I', d, 16)[0]
    off = 32
    segs = []
    for _ in range(n):
        cmd, sz = struct.unpack_from('<II', d, off)
        if cmd == 0x19:
            va, vs, fo, fs = struct.unpack_from('<QQQQ', d, off + 24)
            segs.append((va, vs, fo, fs))
        off += sz
    return d, segs


def is_zero(d, segs, va, span):
    for sva, vs, fo, fs in segs:
        if sva <= va < sva + vs:
            if va - sva + span > fs:
                return None
            chunk = d[fo + va - sva: fo + va - sva + span]
            return not any(chunk)
    return None


def check_cave_code(probe):
    """Static checks on a probe's own source that catch the bugs that cost hardware boots.

    These are pattern checks, not a disassembler. They exist because a probe that reaches the
    right ADDRESS by the wrong INSTRUCTION still passes an address-only lint and then corrupts
    the kernel on hardware.

    Every finding here is a defect that actually happened during this bring-up.
    """
    src = probe.read_text()
    out = []

    # (1) Rejoin must be a BRANCH, not a BRANCH-WITH-LINK. `bl` lands at the right address but
    #     writes x30/lr, silently corrupting the caller's return address on every iteration that
    #     takes the benign path. i106 shipped with exactly this and it went unnoticed for a boot.
    #     The HOOK itself is legitimately a `bl` (put(SITE, bl(SITE, CAVE))), so skip that one --
    #     only a branch that returns INTO the patched function is a defect.
    for line in src.splitlines():
        if 'put(' not in line or ', bl(' not in line:
            continue
        if 'bl(SITE' in line:          # the hook is legitimately a bl
            continue
        out.append(f'rejoin written as bl(...) on line {line.strip()!r}: use a plain b '
                   f'(0x14000000 | disp) -- bl clobbers x30/lr')

    # (2) A render loop that uses x8/x9 as scratch will destroy the array base and the loop
    #     COUNT (x9) that the hooked function still needs. Require an explicit save/restore.
    uses_x9 = re.search(r'\\b(?:lsr|and|mov)\\s+w9\\b', src) or re.search(r'\bw9\b', src)
    has_save = 'stp' in src and 'ldp' in src
    if uses_x9 and not has_save:
        out.append('render path uses w9 as scratch but no stp/ldp save-restore found: '
                   'x9 is the array loop count and must be preserved')

    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('probe_dir', type=Path)
    ap.add_argument('probes', nargs='+')
    ap.add_argument('--kernel', type=Path)
    a = ap.parse_args()

    base = a.probe_dir
    if not base.is_dir():
        print(f'probe-lint: no such directory: {base}', file=sys.stderr)
        return 2

    occupied = []      # (start, end, label) for cave-space writes
    scratch = []       # (addr, label) for shared scratch slots
    failures = 0
    probes = []

    for name in a.probes:
        p = base / name
        if not p.is_file():
            print(f'probe-lint: missing probe: {p}', file=sys.stderr)
            failures += 1
            continue
        probes.append(p)
        regs = read_regions(p)
        if not regs:
            print(f'probe-lint: {name}: no cave constants found '
                  f'(expected one of {", ".join(REGION_NAMES)})', file=sys.stderr)
            failures += 1
            continue
        if 'CAVE' in regs:
            span = regs.get('_CAVE_SPAN', SPAN_HINTS['CAVE'])
            occupied.append((regs['CAVE'], regs['CAVE'] + span, name, span))
        for slot in ('STASH', 'RENDER', 'CALLSTASH', 'ENTRYSTASH', 'REC', 'EV'):
            if slot in regs:
                # scratch windows: 32 bytes for small slots, 128 for render buffers
                scratch.append((regs[slot], 128 if slot in ('RENDER',) else 64, name, slot))

    print('probe-lint: cave regions')
    for start, end, name, span in sorted(occupied):
        print(f'  {name:20s} {hex(start)}..{hex(end)}  ({hex(span)} claimed)')

    print('probe-lint: scratch slots')
    for addr, span, name, slot in sorted(scratch):
        print(f'  {name:20s} {slot:12s} {hex(addr)}..{hex(addr + span)}')

    print('probe-lint: overlaps')
    found = False
    # A probe must not sit inside a cave the build pipeline already filled.
    for start, end, name, _span in occupied:
        for ps, pe, plabel in PIPELINE_CAVES:
            if start < pe and ps < end:
                found = True
                clash = f' [{hex(max(start, ps))},{hex(min(end, pe))})'
                print(f'  OVERLAP pipeline: {name}{clash} falls inside '
                      f'{plabel} [{hex(ps)},{hex(pe)})', file=sys.stderr)
    for hs, he, hname in KNOWN_HAZARDS:
        if any(s < he and hs < e for s, e, _n, _sp in occupied) and not any(
                n == hname for _s, _e, n, _sp in occupied):
            print(f'  WARNING known hazard: {hname} cave overlap is a documented issue',
                  file=sys.stderr)
    for i in range(len(occupied)):
        for j in range(i + 1, len(occupied)):
            a0, a1, an, _ = occupied[i]
            b0, b1, bn, _ = occupied[j]
            if a0 < b1 and b0 < a1:
                found = True
                print(f'  OVERLAP caves: {an} [{hex(a0)},{hex(a1)}) and '
                      f'{bn} [{hex(b0)},{hex(b1)})', file=sys.stderr)
    for i in range(len(scratch)):
        for j in range(i + 1, len(scratch)):
            a0, a1, an, aslot = scratch[i]
            b0, b1, bn, bslot = scratch[j]
            if a0 < b1 and b0 < a1 and an != bn:
                found = True
                print(f'  OVERLAP scratch: {an}.{aslot} [{hex(a0)},{hex(a1)}) and '
                      f'{bn}.{bslot} [{hex(b0)},{hex(b1)})', file=sys.stderr)
    if not found:
        print('  none')

    if a.kernel:
        if not a.kernel.is_file():
            print(f'probe-lint: no such kernel: {a.kernel}', file=sys.stderr)
            return 2
        d, segs = segments(a.kernel)
        print(f'probe-lint: zero-check against {a.kernel.name}')
        for start, end, name, span in sorted(occupied):
            zero = is_zero(d, segs, start, span)
            if zero is None:
                print(f'  {name}: {hex(start)} is outside any segment / past the file', file=sys.stderr)
                found = True
            elif zero:
                print(f'  {name}: {hex(start)}..{hex(end)} all zero  ok')
            else:
                print(f'  {name}: {hex(start)}..{hex(end)} NOT fully zero  <-- cave not free',
                      file=sys.stderr)
                found = True

    print('probe-lint: cave code sanity')
    for p in probes:
        for msg in check_cave_code(p):
            print(f'  {p.name}: {msg}', file=sys.stderr)
            found = True

    return 1 if (found or failures) else 0


if __name__ == '__main__':
    sys.exit(main())
