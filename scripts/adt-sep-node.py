#!/usr/bin/env python3
"""Add an empty /arm-io/sep node to an Apple device tree.

Usage: adt-sep-node.py <in.adt> <out.adt>
MobileGestalt answers "HasSEP" with yes when IODeviceTree:/arm-io/sep has a name. profiled keeps the public passcode data (keyboard type, code
length) only on a device with HasSEP: without the node it stores nothing, and every passcode gets the full keyboard on the lock screen (kaud155).
The node has no compatible and no registers, so no driver starts on it; the keystore and credential manager stand-ins stay the only ones."""
import importlib.util
import sys
from pathlib import Path

spec = importlib.util.spec_from_file_location('adt_product_props', Path(__file__).resolve().parent / 'bringup-24A446/adt-product-props.py')
adt = importlib.util.module_from_spec(spec)
spec.loader.exec_module(adt)


def add(blob):
    tree, end = adt.parse(blob)
    if adt.serialize(tree) != blob[:end]:
        raise SystemExit('the device tree does not survive a round trip')
    arm_io = next((child for child in tree[1] if adt.node_name(child) == 'arm-io'), None)
    if arm_io is None:
        raise SystemExit('no /arm-io')
    if any(adt.node_name(child) == 'sep' for child in arm_io[1]):
        raise SystemExit('/arm-io/sep is already there')
    arm_io[1].append(([('name', b'sep\0', 0)], []))
    out = adt.serialize(tree)
    if adt.serialize(adt.parse(out)[0]) != out:
        raise SystemExit('the new device tree does not survive a round trip')
    return out


if __name__ == '__main__':
    if len(sys.argv) != 3:
        raise SystemExit(__doc__)
    Path(sys.argv[2]).write_bytes(add(Path(sys.argv[1]).read_bytes()))
