#!/usr/bin/env python3
"""i162 diagnostic: retain ownership-panic evidence for the periodic log writer.

The failing thread sleeps forever after recording the failure, allowing the
logger to run. This is not a lock fix and must not ship as production behavior.
"""
import pathlib
import struct
import subprocess
import sys
import tempfile

path = pathlib.Path(sys.argv[1])
data = bytearray(path.read_bytes())
segments, names = [], {}
cursor = 32
for _ in range(struct.unpack_from('<I', data, 16)[0]):
    command, size = struct.unpack_from('<II', data, cursor)
    if command == 0x19:
        segments.append(struct.unpack_from('<QQQQ', data, cursor + 24))
    cursor += size


def offset(va, size=4):
    return next(fo + va - start for start, _, fo, length in segments
                if start <= va and va + size <= start + length)


for line in subprocess.run(['llvm-nm', str(path)], capture_output=True, text=True, check=True).stdout.splitlines():
    fields = line.split()
    if len(fields) == 3 and len(fields[0]) == 16 and all(c in '0123456789abcdef' for c in fields[0]):
        names[fields[2]] = int(fields[0], 16)


def branch(source, target, link=False):
    delta = target - source
    assert delta % 4 == 0 and -(1 << 27) <= delta < (1 << 27)
    return (0x94000000 if link else 0x14000000) | ((delta // 4) & 0x3ffffff)


def assemble(text):
    with tempfile.TemporaryDirectory() as directory:
        obj, binary = pathlib.Path(directory) / 'a.o', pathlib.Path(directory) / 'a.bin'
        subprocess.run(['llvm-mc', '-triple=aarch64', '-mattr=+pauth', '-filetype=obj', '-o', str(obj)],
                       input=text, text=True, check=True)
        subprocess.run(['llvm-objcopy', '-O', 'binary', '-j', '.text', str(obj), str(binary)], check=True)
        blob = binary.read_bytes()
    return list(struct.unpack('<%dI' % (len(blob) // 4), blob))


cave, fmt = 0xfffffff00ab15c00, 0xfffffff00ab15e00
assert not any(data[offset(cave):offset(cave) + 0x280]), 'diagnostic cave occupied'
code = assemble('''sub sp,sp,#0x80
mov x19,x0
mov x20,x1
mov x9,x30
xpaci x9
movz x10,#0x4000
movk x10,#0x700,lsl #16
movk x10,#0xfff0,lsl #32
movk x10,#0xffff,lsl #48
sub x9,x9,x10
stp x9,x19,[sp]
str x20,[sp,#16]
ldp x9,x11,[x19]
stp x9,x11,[sp,#24]
stp xzr,xzr,[sp,#40]
str xzr,[sp,#56]
mov x12,x29
''')
for index in range(3):
    code += assemble('tbz x12,#63,1f\nldr x9,[x12,#8]\nxpaci x9\nsub x9,x9,x10\nstr x9,[sp,#%d]\nldr x12,[x12]\n1:\n' % (40 + 8 * index))
code += assemble('movz x0,#0x5e00\nmovk x0,#0xab1,lsl #16\nmovk x0,#0xfff0,lsl #32\nmovk x0,#0xffff,lsl #48\n')
code.append(branch(cave + len(code) * 4, names['_IOLog'], True))
loop = cave + len(code) * 4
code += assemble('mov w0,#1000\n')
code.append(branch(cave + len(code) * 4, names['_IOSleep'], True))
code.append(branch(cave + len(code) * 4, loop))
assert len(code) * 4 <= fmt - cave
for index, word in enumerate(code):
    struct.pack_into('<I', data, offset(cave) + index * 4, word)
text = b'LOCKFAIL caller %llx object %llx arg1 %llx words %llx %llx frames %llx %llx %llx\n\0'
assert len(text) <= 0x80
data[offset(fmt):offset(fmt) + len(text)] = text
for name in ('___lck_mtx_not_owned_panic', '___lck_ticket_not_owned_panic', '___vm_entry_lock_unowned_panic'):
    site = names[name] + 4
    expected = 0xd101c3ff if name == '___vm_entry_lock_unowned_panic' else 0xd100c3ff
    assert struct.unpack_from('<II', data, offset(site - 4)) == (0xd503237f, expected)
    struct.pack_into('<I', data, offset(site), branch(site, cave))
path.write_bytes(data)
print('PASS: mutex/ticket ownership failures log then sleep for durable capture; assertions not bypassed')
