#!/usr/bin/env python3
"""DarwinBoot's checks on a kernel (DarwinBootPkg/Driver/DarwinBoot.c ParseKernelHeader, ParseKernel) on the host: names the rule behind the
boot menu's "Load Error" before the phone sees the image. Usage: check-darwinboot-load.py <kernel.macho>..."""
import struct
import sys
from pathlib import Path

WINDOW, BLOCK, U64MAX = 0x10000000, 0x200000, (1 << 64) - 1


class Refused(Exception):
    pass


def need(ok, why):
    if not ok:
        raise Refused(why)


def header(b, at):
    need(len(b) - at >= 32 and at <= len(b), 'header outside the file')
    magic, cpu, sub, kind, count, size = struct.unpack_from('<6I', b, at)
    need(magic == 0xfeedfacf and cpu == 0x100000c and sub & 0xffffff in (0, 2) and (kind == 2 or at == 0 and kind == 12), 'not an arm64 kernel')
    need(size <= len(b) - at - 32, 'load commands outside the file')
    o, end, entry, segs = at + 32, at + 32 + size, None, []
    for _ in range(count):
        need(end - o >= 8, 'load command count')
        cmd, length = struct.unpack_from('<II', b, o)
        need(length >= 8 and not length & 7 and length <= end - o, f'load command {cmd:#x} at {o:#x}: length {length}')
        if cmd == 0x19:
            name = b[o + 8:o + 24].rstrip(b'\0').decode()
            va, vs, fo, fs = struct.unpack_from('<4Q', b, o + 24)
            prot, nsects = struct.unpack_from('<II', b, o + 60)
            need(length >= 72 and nsects <= (length - 72) // 80 and len(segs) < 64, f'{name}: section count')
            if vs:
                need(vs <= WINDOW and va <= U64MAX - vs and fs <= vs and fo <= len(b) and fs <= len(b) - fo,
                     f'{name}: address {va:#x}, size {vs:#x}, file {fo:#x}+{fs:#x} of {len(b):#x}')
                segs.append((name, va, vs, fo, fs, prot))
        elif cmd == 5:
            need(entry is None and length == 288 and struct.unpack_from('<II', b, o + 8) == (6, 68), 'LC_UNIXTHREAD')
            entry = struct.unpack_from('<Q', b, o + 272)[0]
        o += length
    need(o == end and entry is not None and segs, 'load command size, entry point or segments')
    for i, (n, va, vs, *_) in enumerate(segs):
        for m, va2, vs2, *_ in segs[:i]:
            need(not (va < va2 + vs2 and va2 < va + vs), f'{n} {va:#x}+{vs:#x} overlaps {m} {va2:#x}+{vs2:#x}')
    base, top = min(s[1] for s in segs), max(s[1] + s[2] for s in segs)
    need(any(s[1] <= entry < s[1] + s[4] and s[5] & 4 for s in segs), f'entry {entry:#x} is not in an executable segment')
    need(not entry & 3 and not base & 0xfff and top - base <= WINDOW - BLOCK, f'entry, base or span {top - base:#x}')
    return segs, entry


def kernel_header(b):
    """File offset of com.apple.kernel's own header in a collection."""
    o, end = 32, 32 + struct.unpack_from('<I', b, 20)[0]
    while o < end:
        cmd, length = struct.unpack_from('<II', b, o)
        if cmd == 0x80000035:
            at, name = struct.unpack_from('<QI', b, o + 16)
            if bytes(b[o + name:o + length]).split(b'\0')[0] == b'com.apple.kernel':
                return at
        o += length
    return None


def kext_data(b, at, segs):
    """XNU maps the kexts' data from the kernel's empty __PRELINK_DATA to the end of the collection's __DATA (arm_vm_init.c, asserts off in
    RELEASE). A marker outside it gives a negative size: the kexts' data stays unmapped and startup hangs without a log (kaud27 to kaud33)."""
    root = next((s for s in segs if s[0] == '__DATA'), None)
    o, end = at + 32, at + 32 + struct.unpack_from('<I', b, at + 20)[0]
    while o < end:
        cmd, length = struct.unpack_from('<II', b, o)
        if cmd == 0x19 and b[o + 8:o + 24].rstrip(b'\0') == b'__PRELINK_DATA':
            va, size = struct.unpack_from('<QQ', b, o + 24)
            need(root and not size and root[1] <= va <= root[1] + root[2], f'__PRELINK_DATA {va:#x}+{size:#x} is not an empty marker in __DATA')
        o += length


def check(b):
    segs, entry = header(b, 0)
    if struct.unpack_from('<I', b, 12)[0] != 12:
        return
    o, end, found = 32, 32 + struct.unpack_from('<I', b, 20)[0], False
    while o < end:
        cmd, length = struct.unpack_from('<II', b, o)
        if cmd == 0x80000035:
            va, at, name_at = struct.unpack_from('<QQI', b, o + 8)
            need(length >= 40 and 32 <= name_at < length and 0 in b[o + name_at:o + length], f'fileset entry at {o:#x}')
            name = b[o + name_at:o + length].split(b'\0')[0].decode()
            need(at <= len(b) - 32 and not at & 7, f'{name}: header {at:#x}')
            need(any(f <= at and at - f + 32 <= fs and va == v + at - f for _, v, _, f, fs, _ in segs), f'{name}: header {at:#x} not loaded at {va:#x}')
            if name == 'com.apple.kernel':
                kind, flags = struct.unpack_from('<I', b, at + 12)[0], struct.unpack_from('<I', b, at + 24)[0]
                need(not found and kind == 2 and b[at + 8:at + 12] == b[8:12] and flags & 0x80000000,
                     f'{name}: file type {kind}, CPU subtype {b[at + 8:at + 12].hex()} (collection {b[8:12].hex()}), flags {flags:#x}')
                found = True
                kext_data(b, at, segs)
                child, child_entry = header(b, at)
                need(child_entry == entry, f'{name}: entry {child_entry:#x}, collection {entry:#x}')
                for n, v, s, f, fs, prot in child:
                    need(any(pv <= v and v + s <= pv + ps and not prot & ~pp and (not fs or v - pv + fs <= pfs and f == pf + v - pv)
                             for _, pv, ps, pf, pfs, pp in segs),
                         f'{name}: {n} {v:#x}+{s:#x} file {f:#x}+{fs:#x} protection {prot} is not inside one loaded segment')
        o += length
    need(found, 'no com.apple.kernel entry')


def main():
    bad = False
    for path in sys.argv[1:]:
        try:
            check(Path(path).read_bytes())
            print(f'PASS {path}')
        except Refused as e:
            bad = True
            print(f'REFUSED {path}: {e}')
    sys.exit(bad)


if __name__ == '__main__':
    main()
