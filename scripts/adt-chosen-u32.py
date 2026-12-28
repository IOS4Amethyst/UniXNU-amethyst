#!/usr/bin/env python3
"""Set u32 properties of /chosen, or of another top-level node (node/name), in an Apple device tree: the switches that no longer fit
on the boot command line, and the kernel's /defaults.

Usage: adt-chosen-u32.py <in.adt> <out.adt> name=value [name=value ...]     (value: a number, or "off" to remove the property)
Modem: amethyst-modem=N amethyst-wifi-window=1 [amethyst-modem-loadstate=1] (package/modem/AmethystModem.cpp).
Sleep: defaults/sleep-disabled=1. Without it iOS puts the unplugged phone to system sleep when the screen is off, which this board can
neither finish nor leave (kaud126: black screen, IOPMrootDomain spinning). UniXNU-sheng's make-sheng-adt.py sets it too."""
import importlib.util
import struct
import sys
from pathlib import Path

spec = importlib.util.spec_from_file_location('adt_product_props', Path(__file__).resolve().parent / 'bringup-24A446/adt-product-props.py')
adt = importlib.util.module_from_spec(spec)
spec.loader.exec_module(adt)


def apply(blob, settings):
    tree, end = adt.parse(blob)
    if adt.serialize(tree) != blob[:end]:
        raise SystemExit('the device tree does not survive a round trip')
    for name, value in settings:
        where, _, name = name.rpartition('/')
        where = where or 'chosen'
        node = next((child for child in tree[1] if adt.node_name(child) == where), None)
        if node is None:
            raise SystemExit(f'no /{where}')
        props = node[0]
        if not 0 < len(name) < 32:
            raise SystemExit(f'{name!r}: a property name has 1 to 31 characters')
        at = next((i for i, p in enumerate(props) if p[0] == name), None)
        if value is None:
            if at is not None:
                del props[at]
        elif at is None:
            props.append((name, struct.pack('<I', value), 0))
        else:
            props[at] = (name, struct.pack('<I', value), props[at][2])
    return adt.serialize(tree) + blob[end:]


if __name__ == '__main__':
    if len(sys.argv) < 4:
        raise SystemExit(__doc__)
    wanted = []
    for item in sys.argv[3:]:
        name, _, value = item.partition('=')
        wanted.append((name, None if value == 'off' else int(value, 0)))
    source, target = Path(sys.argv[1]), Path(sys.argv[2])
    if target.exists() and target.samefile(source):
        raise SystemExit('write to another file')
    target.write_bytes(apply(source.read_bytes(), wanted))
