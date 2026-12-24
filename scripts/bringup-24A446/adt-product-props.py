#!/usr/bin/env python3
"""Set the /product properties of an OS profile's ["adt"."product"] tables in an existing Apple device tree (kernel.macho.adt).

The RAM images reuse a packed payload's ADT, so a /product property added to the profile reaches the phone only when the ADT is rebuilt.
This writes the profile's string, u32 and bytes tables into /product of a given ADT instead: an existing property is replaced in
place, a new one is appended. A table below ["adt"."product"] (haptics, audio) is a child node, created when it is missing. Nothing else
in the tree changes.

Usage: adt-product-props.py <profile.toml> <in.adt> <out.adt> [--only name,name] [--chosen name=u32 ...]
--chosen also sets a u32 property of /chosen (a driver switch, e.g. amethyst-wifi-opts=2).
"""
import argparse
import struct
import tomllib
from pathlib import Path


def parse(blob, at=0):
    """(properties [(name, bytes, flags)], children, end)"""
    count, kids = struct.unpack_from('<II', blob, at)
    at += 8
    props = []
    for _ in range(count):
        name = blob[at:at + 32].split(b'\0')[0].decode()
        raw = struct.unpack_from('<I', blob, at + 32)[0]
        size, flags = raw & 0x7fffffff, raw & 0x80000000
        at += 36
        props.append((name, blob[at:at + size], flags))
        at += (size + 3) & ~3
    children = []
    for _ in range(kids):
        child, at = parse(blob, at)
        children.append(child)
    return (props, children), at


def serialize(tree):
    props, children = tree
    out = bytearray(struct.pack('<II', len(props), len(children)))
    for name, data, flags in props:
        out += name.encode().ljust(32, b'\0') + struct.pack('<I', len(data) | flags) + data + b'\0' * (-len(data) % 4)
    for child in children:
        out += serialize(child)
    return bytes(out)


def node_name(tree):
    return next((d for n, d, _ in tree[0] if n == 'name'), b'').split(b'\0')[0].decode()


def encode(kind, value):
    if kind == 'string':
        return value.encode() + b'\0'
    if kind == 'u32':
        return struct.pack('<I', int(value, 0) if isinstance(value, str) else value)
    if kind == 'bytes':
        return bytes.fromhex(value)
    raise SystemExit(f'unsupported property type {kind}')


KINDS = ('string', 'u32', 'bytes')


def child_tables(table):
    """{node name: its string/u32/bytes tables} for the nodes below /product."""
    return {name: value for name, value in table.items() if name not in KINDS and isinstance(value, dict)}


def set_props(props, values, where=''):
    for name, data in values.items():
        if len(name) >= 32:
            raise SystemExit(f'{name}: ADT property names are at most 31 bytes')
        at = next((i for i, (n, _, _) in enumerate(props) if n == name), None)
        if at is None:
            props.append((name, data, 0))
            print(f'add     {where}{name} = {data.hex()}')
        elif props[at][1] != data:
            print(f'replace {where}{name}: {props[at][1].hex()} -> {data.hex()}')
            props[at] = (name, data, props[at][2])


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('profile', type=Path)
    ap.add_argument('adt_in', type=Path)
    ap.add_argument('adt_out', type=Path)
    ap.add_argument('--only', help='comma-separated property names to set (default: every property of the tables)')
    ap.add_argument('--chosen', action='append', default=[], metavar='NAME=U32', help='set a u32 property of /chosen')
    args = ap.parse_args()
    table = tomllib.loads(args.profile.read_text())['adt']['product']
    wanted = set(args.only.split(',')) if args.only else None
    def pick(tables):
        return {name: encode(kind, value) for kind in KINDS for name, value in tables.get(kind, {}).items() if wanted is None or name in wanted}
    values = pick(table)
    nodes = {name: pick(tables) for name, tables in child_tables(table).items()}
    found = set(values).union(*nodes.values())
    if wanted and wanted - found:
        raise SystemExit(f'not in the profile: {sorted(wanted - found)}')
    blob = args.adt_in.read_bytes()
    tree, end = parse(blob)
    if end != len(blob):
        raise SystemExit(f'{args.adt_in}: {len(blob) - end} trailing bytes after the tree')
    product = next((c for c in tree[1] if node_name(c) == 'product'), None)
    if product is None:
        raise SystemExit('no /product node')
    set_props(product[0], values)
    for name, data in nodes.items():
        if not data:
            continue
        child = next((c for c in product[1] if node_name(c) == name), None)
        if child is None:
            child = ([('name', name.encode() + b'\0', 0)], [])
            product[1].append(child)
            print(f'add     /product/{name}')
        set_props(child[0], data, name + '/')
    if args.chosen:
        chosen = next((c for c in tree[1] if node_name(c) == 'chosen'), None)
        if chosen is None:
            raise SystemExit('no /chosen node')
        set_props(chosen[0], {name: encode('u32', value) for name, _, value in (item.partition('=') for item in args.chosen)}, '/chosen/')
    out = serialize(tree)
    if serialize(parse(blob)[0]) != blob:
        raise SystemExit('round trip of the input tree differs: refusing to write')
    args.adt_out.write_bytes(out)
    print(f'{args.adt_out}: {len(blob)} -> {len(out)} bytes')


if __name__ == '__main__':
    main()
