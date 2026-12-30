#!/usr/bin/env python3
"""Host checks for the modem (package/modem) and for the storage driver's refusal to write modemst1, modemst2, fsg, fsc and persist: builds
package/modem/tests/modem_host.c and the storage driver's tests/ProtectedPartitions.cpp (argument 1: the patched drivers/ShengUfs) with ASan and UBSan and runs them. Also refuses
storage calls in package/modem: the modem may use four reading functions and nothing else of the driver."""
import re
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
MODEM, WIFI, TOUCH = ROOT / 'package/modem', ROOT / 'package/wifi', ROOT / 'package/touch'
SAN = ['-g', '-O1', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined', '-fno-sanitize-recover=all']
ALLOWED = {'native_ufs_nv_find', 'native_ufs_nv_read', 'native_ufs_part_find', 'native_ufs_part_read'}
UFS = Path(sys.argv[1]).resolve()
FORBIDDEN = r'vnode_open|vn_rdwr|VNOP_|IOStorage|IOMedia|native_ram_block|FWRITE|UIO_WRITE'

for path in sorted(MODEM.glob('*.*')):
    text = path.read_text()
    calls = set(re.findall(r'\bnative_ufs_\w+', text)) - ALLOWED
    if calls or re.search(FORBIDDEN, text):
        raise SystemExit(f'{path.name}: storage access beyond the read-only copy: {calls or re.search(FORBIDDEN, text).group(0)}')
with tempfile.TemporaryDirectory() as tmp:
    out = Path(tmp)
    sources = [MODEM / 'tests/modem_host.c', *sorted(MODEM.glob('*.c')), WIFI / 'QcomMdt.c', WIFI / 'QcomSmp2p.c', TOUCH / 'QcomQrtr.c']
    subprocess.run(['clang', '-std=gnu11', '-D_GNU_SOURCE', *SAN, '-I', MODEM, '-I', WIFI, '-I', TOUCH, *sources, '-o', out / 'modem'], check=True)
    subprocess.run([out / 'modem'], check=True, timeout=300)
    # a firmware partition: a FAT16 volume with long names and, for the image, a made-up modem.mdt with its pieces
    tree = out / 'image'
    (tree / 'modem_pr/a long directory').mkdir(parents=True)
    (tree / 'modem_pr/a long directory/One File.txt').write_text('hello')
    (tree / 'modem_pr/empty.txt').write_text('')
    pieces = [b'', bytes(range(256)) * 90, b'', b'H' * 200]
    heads = 52 + 32 * len(pieces)
    offsets, at = [0], 4096
    for data in pieces[1:]:
        offsets.append(at); at += (len(data) + 4095) & ~4095
    base = 0x8ac00000
    table = [(0, 0, 0, 0, heads, 0, 7 << 24, 0), (1, offsets[1], base, base, len(pieces[1]), 0x8000, 5, 4096),
             (1, offsets[2], base + 0x8000, base + 0x8000, 0, 0x1000, 6, 4096), (0, offsets[3], 0, 0, 200, 200, 2 << 24, 0)]
    elf = b'\x7fELF\x01\x01\x01' + bytes(9) + struct.pack('<HHIIIIIHHHHHH', 2, 164, 1, base, 52, 0, 0, 52, 32, len(pieces), 0, 0, 0)
    elf += b''.join(struct.pack('<8I', *row) for row in table)
    (tree / 'modem.mdt').write_bytes(elf + pieces[3])
    for i in (1, 3):
        (tree / f'modem.b{i:02}').write_bytes(pieces[i])
    (out / 'secret.txt').write_text('no')
    with open(out / 'fat', 'wb') as f:
        f.truncate(20 << 20)
    subprocess.run(['mformat', '-i', out / 'fat', '-T', '40960', '-h', '16', '-s', '63', '-c', '4', '::'], check=True)
    subprocess.run(['mcopy', '-s', '-i', out / 'fat', tree, out / 'secret.txt', '::/'], check=True)
    subprocess.run([out / 'modem', out / 'fat'], check=True, timeout=300, cwd=out)
    want = bytearray(offsets[3] + 200)
    want[:heads] = elf[:heads]
    for i in (1, 3):
        want[offsets[i]:offsets[i] + len(pieces[i])] = pieces[i]
    assert (out / 'joined.bin').read_bytes() == want
    # /chosen switches: set, change, remove; everything else stays as it was
    node = lambda props, kids=(): struct.pack('<II', len(props), len(kids)) + b''.join(
        n.encode().ljust(32, b'\0') + struct.pack('<I', len(d)) + d + bytes(-len(d) % 4) for n, d in props) + b''.join(kids)
    keep = ('debug', b'abcde')
    adt = lambda *more: node([('name', b'device-tree\0')], [node([('name', b'chosen\0'), keep, *more]), node([('name', b'product\0')])])
    u32 = lambda v: struct.pack('<I', v)
    (out / 'a').write_bytes(adt())
    def edit(source, target, *items):
        subprocess.run([sys.executable, ROOT / 'scripts/adt-chosen-u32.py', out / source, out / target, *items], check=True)
        return (out / target).read_bytes()
    assert edit('a', 'b', 'amethyst-modem=2', 'amethyst-wifi-window=1') == adt(('amethyst-modem', u32(2)), ('amethyst-wifi-window', u32(1)))
    assert edit('b', 'c', 'amethyst-modem=3') == adt(('amethyst-modem', u32(3)), ('amethyst-wifi-window', u32(1)))
    assert edit('c', 'd', 'amethyst-modem=off', 'amethyst-wifi-window=off') == adt()
    subprocess.run(['clang++', '-std=c++17', *SAN, UFS / 'tests/ProtectedPartitions.cpp', '-o', out / 'ufs'], check=True)
    subprocess.run([out / 'ufs'], check=True, timeout=60)
print('PASS: modem host checks')
