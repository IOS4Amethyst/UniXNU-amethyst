#!/usr/bin/env python3
"""Correct original a3ea770: gate-open release CAS, not gate-try-close acquire CAS."""
import pathlib
import struct
import subprocess
import sys

path = pathlib.Path(sys.argv[1])
data = bytearray(path.read_bytes())
segments, symbols = [], {}
cursor = 32
for _ in range(struct.unpack_from('<I', data, 16)[0]):
    command, size = struct.unpack_from('<II', data, cursor)
    if command == 0x19:
        segments.append(struct.unpack_from('<QQQQ', data, cursor + 24))
    cursor += size


def offset(va):
    return next(fo + va - start for start, _, fo, size in segments if start <= va and va + 8 <= start + size)


for line in subprocess.run(['llvm-nm', str(path)], capture_output=True, text=True, check=True).stdout.splitlines():
    fields = line.split()
    if len(fields) == 3 and len(fields[0]) == 16 and all(c in '0123456789abcdef' for c in fields[0]):
        symbols[fields[2]] = int(fields[0], 16)
base, slot = 0xfffffff007004000, 0xfffffff0081848f0
old = struct.unpack_from('<Q', data, offset(slot))[0]
assert base + (old & 0x3fffffff) == symbols['_lck_rw_gate_try_close'], 'unexpected old binding'
target = symbols['_lck_rw_gate_open']
assert struct.unpack_from('<III', data, offset(target)) == (0xd503245f, 0xaa0103e0, 0x14000001)
assert target + 12 == symbols['_gate_open']
new = (old & ~0x3fffffff) | (target - base)
assert new >> 30 == old >> 30
struct.pack_into('<Q', data, offset(slot), new)
path.write_bytes(data)
print(f'PASS: APFS gate open {slot:#x}: {old:#x} -> {new:#x}')
