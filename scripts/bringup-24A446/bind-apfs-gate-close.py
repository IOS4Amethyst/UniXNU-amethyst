#!/usr/bin/env python3
"""Rebind reviewed APFS lck_rw_gate_close slot; preserve format-8 chain metadata.

Original call +322ca28 -> thunk a2bd9a4 -> slot 81848d8 -> a3ea654.
The original inlines gate_close with gate argument x1; the native export forwards
x1 to gate_close. Both verify the gate, acquire current-thread ownership and panic
on existing ownership. This is not interchangeable with try_close/open/steal.
"""
import pathlib
import struct
import subprocess
import sys

path = pathlib.Path(sys.argv[1])
data = bytearray(path.read_bytes())
segments = []
cursor = 32
for _ in range(struct.unpack_from('<I', data, 16)[0]):
    command, size = struct.unpack_from('<II', data, cursor)
    if command == 0x19:
        segments.append(struct.unpack_from('<QQQQ', data, cursor + 24))
    cursor += size


def offset(va):
    return next(fo + va - start for start, _, fo, size in segments
                if start <= va and va + 8 <= start + size)


symbols = {}
for line in subprocess.run(['llvm-nm', str(path)], capture_output=True, text=True, check=True).stdout.splitlines():
    fields = line.split()
    if len(fields) == 3 and len(fields[0]) == 16 and all(c in '0123456789abcdef' for c in fields[0]):
        symbols[fields[2]] = int(fields[0], 16)
base, slot = 0xfffffff007004000, 0xfffffff0081848d8
old = struct.unpack_from('<Q', data, offset(slot))[0]
assert base + (old & 0x3fffffff) == symbols['_unixnu_fileset_unmapped'], 'slot is not the unmapped binding'
target = symbols['_lck_rw_gate_close']
assert struct.unpack_from('<III', data, offset(target)) == (0xd503245f, 0xaa0103e0, 0x14000001)
assert target + 12 == symbols['_gate_close'], 'wrapper does not forward to gate_close'
relative = target - base
assert 0 <= relative < (1 << 30)
new = (old & ~0x3fffffff) | relative
struct.pack_into('<Q', data, offset(slot), new)
assert new >> 30 == old >> 30
path.write_bytes(data)
print(f'PASS: {slot:#x}: {old:#x} -> {new:#x} (_lck_rw_gate_close {target:#x})')
