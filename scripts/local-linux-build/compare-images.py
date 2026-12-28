#!/usr/bin/env python3
"""File-level comparison of two amethyst RAM boot images (pack-ios27.py layout): Android header, shim, UEFI and every file of the FAT.
usage: compare-images.py OLD.img NEW.img"""
import sys, struct, zlib, subprocess, hashlib, tempfile, pathlib
def files(img):
    image = open(img, 'rb').read(); size = struct.unpack_from('<I', image, 8)[0]
    d = zlib.decompressobj(31); raw = d.decompress(image[4096:4096 + size]) + d.flush()
    out = {'header (minus size)': image[:8] + image[12:4096], 'shim': raw[:192], 'uefi': raw[192:192 + 0x300000]}
    with tempfile.TemporaryDirectory() as t:
        fat = pathlib.Path(t) / 'f'; fat.write_bytes(raw[192 + 0x300000:])
        for p in subprocess.run(['mdir', '-/', '-b', '-i', str(fat), '::'], capture_output=True, check=True).stdout.decode().split():
            if not p.endswith('/'):
                out[p] = subprocess.run(['mtype', '-i', str(fat), p], capture_output=True, check=True).stdout
    return out
a, b = files(sys.argv[1]), files(sys.argv[2])
for k in sorted(set(a) | set(b)):
    ha = hashlib.sha256(a[k]).hexdigest()[:16] if k in a else '-'; hb = hashlib.sha256(b[k]).hexdigest()[:16] if k in b else '-'
    print('SAME' if ha == hb else 'DIFF', k, ha, hb)
toml = b.get('::/EFI/UniXNU/unixnu.toml', b'').decode()
args = [l for l in toml.splitlines() if l.startswith('args = ')]
print('xnu args lines', len(args), 'bytes', len(args[0][8:-1]) if args else None, 'sheng-data-persist=0', 'sheng-data-persist=0' in toml)
