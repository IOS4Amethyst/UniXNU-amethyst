#!/usr/bin/env python3
"""Check reviewed iPhone 24A446 Sandbox dependencies in an extracted shipped kernel.

Usage: python3 check-sandbox-bindings.py ORIGINAL_KERNELCACHE SHIPPED_KERNEL
Does not alter either input. No claim that these dependencies alone fix EPERM.
"""
import hashlib
import json
import pathlib
import struct
import subprocess
import sys

BASE = 0xfffffff007004000


def load(path):
    raw = pathlib.Path(path).read_bytes()
    assert struct.unpack_from('<I', raw)[0] == 0xfeedfacf
    segments, cursor = [], 32
    for _ in range(struct.unpack_from('<I', raw, 16)[0]):
        command, size = struct.unpack_from('<II', raw, cursor)
        assert size >= 8 and cursor + size <= len(raw)
        if command == 0x19:
            segments.append(struct.unpack_from('<QQQQ', raw, cursor + 24))
        cursor += size

    def at(address, size):
        for va, _, offset, backed in segments:
            if va <= address and address + size <= va + backed:
                return raw[offset + address - va:offset + address - va + size]
        raise ValueError(f'unbacked address {address:#x}, size {size:#x}')
    return raw, at


original, source = load(sys.argv[1])
_, shipped = load(sys.argv[2])
assert hashlib.sha256(original).hexdigest() == 'b508b34e17ded04ea54c51399bc486592fb75b8d4629b9bf0c30fbc36d0071b2'
names = {}
for line in subprocess.check_output(['llvm-nm', sys.argv[2]], text=True).splitlines():
    fields = line.split()
    if len(fields) == 3 and len(fields[0]) == 16:
        names[fields[2]] = int(fields[0], 16)
folder = pathlib.Path(__file__).resolve().parent
bindings = json.loads((folder / 'bind.json').read_text())
bindings.update(json.loads((folder / 'data.json').read_text()))
bindings.update(json.loads((folder / 'got-override.json').read_text()))
# ponytail: reviewed fixed sites for this kernelcache only; full matcher should consume per-image fixtures.
reviews = (
    # OSMetaClass.cpp getSuperClass: original/native identical BTI; LDR x0,[x0,#16]; RET.
    (0xfffffff0081740f0, 0xfffffff00aa510a8, 12, 'eacee867bca8bd548e83141056717c7521637cf58fc5b0f7a6a52051439ece7b'),
    # Upstream reviewed identity, re-matched for iPhone: count +20, stamp +12,
    # dictionary +32, 16-byte key/value pairs, block invoke +16; stop/stamp semantics match.
    (0xfffffff008174038, 0xfffffff00aa5b290, 172, '1f40347ba961d532d8575e8f9b32d5eb89f80fbe604b09695fb793c9de33275e'),
    # Same crypto table SHA256 descriptor +48 and context-size guard as native SHA256_Init.
    (0xfffffff008173fe8, 0xfffffff00aaa59d4, 108, 'b0400d39b2d9e7c0e4cbe8fcc7eee85af620fcee05b5e60ec9944824f0e583aa'),
    # Original pointer -> af5a328; constructor aacb038 passes that object and
    # the literal "IORegistryEntry" at 70b1247 to OSMetaClass's constructor.
    (0xfffffff0081747d8, 0xfffffff007c977a0, 0, ''),
    # IOService constructor aae5efc names af5c358 "IOService" (70b1394),
    # superclass af5a328 IORegistryEntry. Original metaClass pointer 7cc9660 -> af5c358.
    (0xfffffff008174810, 0xfffffff007cc9660, 0, ''),
    # proc_platform: NULL -> UINT32_MAX, proc_ro field +64; neighboring
    # min_sdk/sdk use +68/+72. Native platform/min_sdk/sdk use +56/+60/+64.
    # Sandbox compares this return with PLATFORM_MACCATALYST=6/DRIVERKIT=10.
    (0xfffffff008174488, 0xfffffff00a8e0db4, 160, '6c6b8f4b00a8db20c3161aa4cf26a385ae0563386d1ebe8bd851cd4ad284a6a2'),
    (0xfffffff007ef0be8, 0xfffffff00a8e0db4, 160, '6c6b8f4b00a8db20c3161aa4cf26a385ae0563386d1ebe8bd851cd4ad284a6a2'),
    # proc argument; CSSLOT_CODEDIRECTORY=0, magic FADE0C02, identOffset+20.
    # Returns borrowed identifier string, NOT an entitlement object/blob.
    (0xfffffff008174168, 0xfffffff00a8a7614, 152, '2b961c6ddedc09fb4f66882e2b11e58c3c401fd9833281fd29795ee59b12cbcf'),
    (0xfffffff008184600, 0xfffffff00a8a7614, 152, '2b961c6ddedc09fb4f66882e2b11e58c3c401fd9833281fd29795ee59b12cbcf'),
    # proc_csflags(proc, uint64_t *out): EINVAL on NULL, otherwise writes
    # zero-extended proc_ro+36 to *out and returns0; scalar getter is a different ABI.
    (0xfffffff008174408, 0xfffffff00a8e0ca4, 260, '58721b59d5f7f72918726363632bea104747a36d1377d0ffd0a2ef5c2eac6acb'),
    (0xfffffff007ef0b90, 0xfffffff00a8e0ca4, 260, '58721b59d5f7f72918726363632bea104747a36d1377d0ffd0a2ef5c2eac6acb'),
    # Original/native identical BTI; LDR w0,[x0,#36]; RET; upstream identity.
    (0xfffffff008174470, 0xfffffff00a8e7a40, 12, '6093fdd3d959ebd2e704ba0b530470ceee27b3b2f81d673ccc8cdddeed17b8da'),
)
for slot, target, size, digest in reviews:
    before = struct.unpack('<Q', source(slot, 8))[0]
    after = struct.unpack('<Q', shipped(slot, 8))[0]
    assert BASE + (before & 0x3fffffff) == target, f'original slot {slot:#x}'
    if size:
        assert hashlib.sha256(source(target, size)).hexdigest() == digest
    name = bindings[hex(target)]
    assert BASE + (after & 0x3fffffff) == names[name], f'{slot:#x}: {name} not bound'
    assert after >> 30 == before >> 30, f'chain/PAC metadata changed at {slot:#x}'
    print(f'PASS: {slot:#x} -> {names[name]:#x} {name}')
