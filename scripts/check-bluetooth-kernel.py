#!/usr/bin/env python3
"""Compile amethyst's Bluetooth objects against an already built kernel tree (read only) and list what they need from the kernel.

usage: check-bluetooth-kernel.py TREE OUT. The same flags as build-gop-legacy-display-27.py; nothing is linked, no kernel is built."""
import json, subprocess, sys
from pathlib import Path
root = Path(__file__).resolve().parents[1]
tree, out = Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve()
out.mkdir(parents=True, exist_ok=True)
qbt, kit = root / 'drivers/QcaBluetooth', root / 'package/bluetooth'
obj = tree / 'build/xnu/ios-obj/RELEASE_ARM64_BCM2837'
flags = ['-DQBT_SOC_TYPE=QCA_WCN6750', '-Wno-sign-compare', '-Wno-misleading-indentation', '-Wno-dangling-else',
         *(f for d in ('include', 'src', 'shim', 'out/linux') for f in ('-I', str(qbt / d))), '-I', str(kit), '-mgeneral-regs-only']


def build(record, source, extra):
    r = json.loads((obj / record).read_text().strip().rstrip(','))
    cmd, args, i, dst = [], r['arguments'], 0, out / (source.stem + '.o')
    while i < len(args):
        v = args[i]
        if v == r['file']:
            cmd.append(str(source))
        elif v == '-o':
            cmd += ['-o', str(dst)]
            i += 1
        elif v in ('-MF', '-MT', '-MJ'):
            i += 1
        elif v == '-Xclang' and args[i + 1].startswith('-W'):
            i += 1
        elif not v.startswith('-W'):
            cmd.append(v)
        i += 1
    kept = [a for a in args if a.startswith('-Wno-')]
    cmd += ['-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter', *extra, '-I', str(tree / '.cache/xnu-work/osfmk'), *flags, *kept]
    p = subprocess.run(cmd, cwd=r['directory'], text=True, capture_output=True)
    print(('ok   ' if not p.returncode else 'FAIL ') + source.name)
    if p.returncode:
        print(p.stderr[-3500:])
    return p.returncode == 0


ok = True
for s in (qbt / 'src/qbt_core.c', qbt / 'src/qbt_linux.c', qbt / 'src/qbt_geni.c', qbt / 'src/qbt_transport.c', qbt / 'out/linux/btqca.c',
          kit / 'AmethystBtUart.c', kit.parent / 'BluetoothFirmware.c'):
    ok &= build('bsd/RELEASE/kern_exec.o.json', s, [])
ok &= build('iokit/RELEASE/IOPlatformExpert.cpo.json', kit / 'AmethystBluetooth.cpp',
            ['-Wno-unnecessary-virtual-specifier', '-Wno-c99-designator', '-Wno-reorder-init-list', '-Wno-deprecated-enum-enum-conversion'])
sys.exit(not ok)
