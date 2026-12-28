#!/usr/bin/env python3
"""Compile the touch poller (AmethystTouchEvents.cpp with GoodixBerlinDiff.h and GoodixContacts.h) against an already built kernel tree
(read only), with the flags of build-gop-legacy-display-27.py. Nothing is linked.

usage: check-touch-kernel.py TREE OUT"""
import json, subprocess, sys
from pathlib import Path
root = Path(__file__).resolve().parents[1]
tree, out = Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve()
out.mkdir(parents=True, exist_ok=True)
source = root / 'package/touch/AmethystTouchEvents.cpp'
record = tree / 'build/xnu/ios-obj/RELEASE_ARM64_BCM2837/iokit/RELEASE/IOPlatformExpert.cpo.json'
r = json.loads(record.read_text().strip().rstrip(','))
cmd, args, i = [], r['arguments'], 0
while i < len(args):
    v = args[i]
    if v == r['file']:
        cmd.append(str(source))
    elif v == '-o':
        cmd += ['-o', str(out / (source.stem + '.o'))]
        i += 1
    elif v in ('-MF', '-MT', '-MJ') or (v == '-Xclang' and args[i + 1].startswith('-W')):
        i += 1
    elif not v.startswith('-W'):
        cmd.append(v)
    i += 1
cmd += ['-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter', '-Wno-unnecessary-virtual-specifier', '-Wno-c99-designator',
        '-Wno-reorder-init-list', '-Wno-deprecated-enum-enum-conversion', '-I', str(tree / '.cache/xnu-work/osfmk'),
        '-I', str(source.parent), '-mgeneral-regs-only', *(a for a in args if a.startswith('-Wno-'))]
p = subprocess.run(cmd, cwd=r['directory'], text=True, capture_output=True)
print(('FAIL ' + p.stderr[-3500:]) if p.returncode else 'ok   ' + source.name)
sys.exit(p.returncode != 0)
