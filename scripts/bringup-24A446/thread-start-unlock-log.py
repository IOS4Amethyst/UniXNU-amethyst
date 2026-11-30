#!/usr/bin/env python3
"""Instrument kernel_thread_start unlock calls; allow log flush before real unlock.

Diagnostic only: each of the three releases for the reviewed APFS worker is
delayed five seconds. Other thread creation passes through unchanged, including
logger startup. Original unlock checks are preserved. Run on an i166 kernel copy.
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


def offset(va):
    return next(fo + va - start for start, _, fo, size in segments if start <= va and va + 8 <= start + size)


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
        subprocess.run(['llvm-mc', '-triple=aarch64', '-mattr=+pauth', '-filetype=obj', '-o', str(obj)], input=text, text=True, check=True)
        subprocess.run(['llvm-objcopy', '-O', 'binary', '-j', '.text', str(obj), str(binary)], check=True)
        blob = binary.read_bytes()
    return list(struct.unpack('<%dI' % (len(blob) // 4), blob))


cave, fmt = 0xfffffff00ab15c00, 0xfffffff00ab15e00
assert not any(data[offset(cave):offset(cave) + 0x280])
code = assemble('''movz x9,#0xbe7c
movk x9,#0xa2a,lsl #16
movk x9,#0xfff0,lsl #32
movk x9,#0xffff,lsl #48
mov x11,x20
xpaci x11
cmp x11,x9
''')
code.append(0x54000040)  # b.eq PC+8: selected worker enters diagnostic path
code.append(branch(cave + len(code) * 4, names['_lck_mtx_unlock']))
code += assemble('''pacibsp
sub sp,sp,#0x70
stp x29,x30,[sp,#0x60]
str x0,[sp,#0x50]
mov x9,x30
xpaci x9
movz x10,#0x4000
movk x10,#0x700,lsl #16
movk x10,#0xfff0,lsl #32
movk x10,#0xffff,lsl #48
sub x9,x9,x10
str x9,[sp]
sub x9,x0,x10
str x9,[sp,#8]
ldp x9,x10,[x0]
stp x9,x10,[sp,#16]
movz x0,#0x5e00
movk x0,#0xab1,lsl #16
movk x0,#0xfff0,lsl #32
movk x0,#0xffff,lsl #48
''')
code.append(branch(cave + len(code) * 4, names['_IOLog'], True))
code += assemble('mov w0,#5000\n')
code.append(branch(cave + len(code) * 4, names['_IOSleep'], True))
code += assemble('ldr x0,[sp,#0x50]\nldp x29,x30,[sp,#0x60]\nadd sp,sp,#0x70\nautibsp\n')
code.append(branch(cave + len(code) * 4, names['_lck_mtx_unlock']))
assert len(code) * 4 <= fmt - cave
for index, instruction in enumerate(code):
    struct.pack_into('<I', data, offset(cave) + index * 4, instruction)
text = b'THREADUNLOCK caller %llx lock-offset %llx words %llx %llx\n\0'
data[offset(fmt):offset(fmt) + len(text)] = text
for delta in (0x58, 0x64, 0xa8):
    site = names['_kernel_thread_start'] + delta
    assert struct.unpack_from('<I', data, offset(site))[0] == branch(site, names['_lck_mtx_unlock'], True)
    struct.pack_into('<I', data, offset(site), branch(site, cave, True))
path.write_bytes(data)
print('PASS: three verified unlock calls log/delay then tail-call original unlock')
