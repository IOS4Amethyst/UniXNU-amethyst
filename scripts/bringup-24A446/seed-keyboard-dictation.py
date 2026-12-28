#!/usr/bin/env python3
"""Add the two dictation entries UIKit's keyboard needs, two QuartzCore switches and one for sharingd to the .GlobalPreferences.plist of a packed RAM Data seed, without macOS.

Why: with no network, -[AFDictationConnection forcedOfflineDictationIsAvailableForLanguage:synchronous:] builds its cached set of installed
languages from the preference "Offline Dictation Status" (domain com.apple.assistant.support). When that is missing, the set stays nil, and
every question with a nil set posts an availability change. The keyboard dock answers the change by rebuilding itself and asking again, so
the app's main thread stays at 100 % while a keyboard is up (stacks of Settings in gpu42-16kaud7). A dictionary that says "not installed"
gives an empty set, which is kept, and the loop ends. Speech assets that are really installed write their own domain, which wins over this.
DictationLanguagesEnabled (domain com.apple.keyboard.preferences) answers the related per-language question; alone it does not end the loop.
The third entry, CAEnableMedina = false (domain com.apple.coreanimation), is QuartzCore's own switch (CADeviceSupportsMedina) for the camera
and microphone dots drawn by secure display hardware. With product-id in the device tree the phone is known as an iPhone17,2, which has
that hardware; here it is missing, no indicator name is valid, and SpringBoard aborts with CASecureIndicatorLayerInvalidName ("Invalid
indicator name Camera", gpu42-16kaud14) until the system restarts. fuxi patches the check out of QuartzCore; the switch does it unpatched.
The fourth, CAEnableDeepFramebuffer = false, is QuartzCore's switch for wide colour caches: for an extended colour display (MobileGestalt
HasExtendedColorDisplay) CA::OGL::get_flatten_surface_format caches layer groups that have transparency as 'b3a8', two planes read through
the private Metal format 550. The Adreno has no such format and NativeMetal returns no texture, so the group is not drawn. With the switch
off the caches are BGRA. The panel is driven with 8 bits a channel in any case.
The fifth, hasDoneGenuineDeviceCheck = true (domain com.apple.Sharing), marks sharingd's one-time pass over the paired Bluetooth devices as
done. Without a working Bluetooth daemon that pass waits for an answer for ever, inside the set-up of an object sharingd's main thread also
needs, so sharingd answers nobody; Settings then waits 70 s for it before it shows the Wi-Fi password box (gpu42-16kaud57-trace). Nothing is
paired on this phone, so the pass would have nothing to look at.
Only preferences change: no Apple code is touched. They are read with CFPreferences' app functions, which also search .GlobalPreferences.

The file must be stored uncompressed in one 4 KiB block (the seed's own files are). The edit rewrites that block, the inode's data stream
size and the B-tree node's checksum; everything else in the image stays identical, and the script checks that.

Usage: seed-keyboard-dictation.py <in.dbr> <out.dbr> --packer <DarwinBoot/Test/packed_ramdisk.py> [--languages en-US,en_US,en]
"""
import argparse
import importlib.util
import plistlib
import struct
from pathlib import Path

PAGE = 4096
KEY = 'DictationLanguagesEnabled'
STATUS = 'Offline Dictation Status'
INDICATOR = 'CAEnableMedina'
DEEP = 'CAEnableDeepFramebuffer'
SHARING = 'hasDoneGenuineDeviceCheck'
NAME = b'.GlobalPreferences.plist\0'
MOBILE = 501


def fletcher(block):
    """APFS object checksum of a block (over everything after the checksum field)."""
    a = b = 0
    for (word,) in struct.iter_unpack('<I', block[8:]):
        a = (a + word) % 0xffffffff
        b = (b + a) % 0xffffffff
    low = 0xffffffff - (a + b) % 0xffffffff
    high = 0xffffffff - (a + low) % 0xffffffff
    return struct.pack('<II', low, high)


def leaf_records(block):
    """(key, value, value offset) of a file-system tree leaf with variable-size records."""
    flags, level, count, toc_at, toc_len = struct.unpack_from('<HHIHH', block, 32)
    if level or flags & 4:
        return
    toc = 56 + toc_at
    keys = toc + toc_len
    values = PAGE - (40 if flags & 1 else 0)
    for i in range(count):
        ko, kl, vo, vl = struct.unpack_from('<HHHH', block, toc + 8 * i)
        yield block[keys + ko:keys + ko + kl], block[values - vo:values - vo + vl], values - vo


def newest_leaves(raw):
    """The newest copy of each virtual file-system tree node."""
    best = {}
    for number, block in raw.items():
        oid, xid, kind, sub = struct.unpack_from('<QQII', block, 8)
        if kind & 0xffff in (2, 3) and sub & 0xffff == 0xe and fletcher(block) == bytes(block[:8]):
            if oid not in best or best[oid][0] < xid:
                best[oid] = (xid, number)
    return [number for _, number in best.values()]


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('seed', type=Path)
    ap.add_argument('out', type=Path)
    ap.add_argument('--packer', type=Path, required=True)
    ap.add_argument('--languages', default='en-US,en_US,en')
    args = ap.parse_args()
    spec = importlib.util.spec_from_file_location('packed_ramdisk', args.packer)
    packer = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(packer)
    source = args.seed.read_bytes()
    _, regions = packer.regions(source)
    where, raw, cursor = {}, {}, 32 + 16 * len(regions)
    for offset, data in regions:
        for at in range(0, len(data), PAGE):
            where[(offset + at) // PAGE] = cursor + at
            raw[(offset + at) // PAGE] = bytes(data[at:at + PAGE])
        cursor += len(data)
    leaves = newest_leaves(raw)
    ids, inodes, extents = set(), {}, {}
    for number in leaves:
        for key, value, at in leaf_records(raw[number]):
            head = struct.unpack_from('<Q', key)[0]
            oid, kind = head & 0x0fffffffffffffff, head >> 60
            if kind == 9 and key.endswith(NAME):
                ids.add(struct.unpack_from('<Q', value)[0])
            elif kind == 3:
                inodes[oid] = (number, value, at)
            elif kind == 8:
                extents.setdefault(oid, []).append((struct.unpack_from('<Q', key, 8)[0], *struct.unpack_from('<QQ', value)))
    ids = [i for i in ids if i in inodes and struct.unpack_from('<I', inodes[i][1], 72)[0] == MOBILE]
    if len(ids) != 1:
        raise SystemExit(f'expected one .GlobalPreferences.plist owned by mobile, found {len(ids)}')
    number, inode, inode_at = inodes[ids[0]]
    if struct.unpack_from('<I', inode, 68)[0] & 0x20:
        raise SystemExit('the file is compressed')
    count, _ = struct.unpack_from('<HH', inode, 92)
    data_at, size_at = 96 + 4 * count, None
    for i in range(count):
        kind, _, length = struct.unpack_from('<BBH', inode, 96 + 4 * i)
        if kind == 8:
            size_at = data_at
        data_at += (length + 7) & ~7
    private = struct.unpack_from('<Q', inode, 8)[0]
    spans = extents.get(private, [])
    if size_at is None or len(spans) != 1 or spans[0][0] or spans[0][1] & 0x00ffffffffffffff != PAGE:
        raise SystemExit(f'unexpected file layout: {spans}')
    size, block = struct.unpack_from('<Q', inode, size_at)[0], spans[0][2]
    old = plistlib.loads(raw[block][:size])
    names = args.languages.split(',')
    new = {**old, KEY: {name: False for name in names}, STATUS: {name: {'Installed': False} for name in names if '-' in name}, INDICATOR: False, DEEP: False, SHARING: True}
    if new == old:
        args.out.write_bytes(source)
        print('nothing to change: the seed already has all five entries')
        return
    data = plistlib.dumps(new, fmt=plistlib.FMT_BINARY)
    if len(data) > PAGE:
        raise SystemExit('the plist no longer fits its block')
    out = bytearray(source)
    out[where[block]:where[block] + PAGE] = data.ljust(PAGE, b'\0')
    node = bytearray(raw[number])
    struct.pack_into('<Q', node, inode_at + size_at, len(data))
    node[:8] = fletcher(node)
    out[where[number]:where[number] + PAGE] = node
    changed = {n for n, at in where.items() if out[at:at + PAGE] != source[at:at + PAGE]}
    if changed != {block, number} or len(out) != len(source):
        raise SystemExit('more than the two expected blocks changed')
    args.out.write_bytes(out)
    print(f'inode {ids[0]}: {size} -> {len(data)} bytes, data block {block}, tree node {number}')
    print(new)
    print(packer.inspect(args.out)[0])


if __name__ == '__main__':
    main()
