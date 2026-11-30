#!/usr/bin/env python3
"""Log failed IOKit MAC-open checks without changing the policy result (i171 layout)."""
import pathlib
import os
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
    return next(fo + va - start for start, _, fo, size in segments
                if start <= va and va + 8 <= start + size)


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


site, cave, fmt = 0xfffffff00a9c4614, 0xfffffff00ab15c00, 0xfffffff00ab15e00
assert struct.unpack_from('<I', data, offset(site))[0] == branch(site, names['_mac_iokit_check_open'], True)
assert not any(data[offset(cave):offset(cave) + 0x280]), 'diagnostic cave occupied'
code = assemble('''pacibsp
sub sp,sp,#0x80
stp x19,x20,[sp,#0x60]
stp x29,x30,[sp,#0x70]
stp x0,x1,[sp,#0x40]
str x2,[sp,#0x50]
''')
code.append(branch(cave + len(code) * 4, names['_mac_iokit_check_open'], True))
code += assemble('mov x19,x0\n')
skip = len(code)
code.append(0)
code.append(branch(cave + len(code) * 4, names['_current_proc'], True))
code.append(branch(cave + len(code) * 4, names['_proc_pid'], True))
if os.environ.get('MACOPEN_IDENTITY') == '1':
    code += assemble('mov x20,x0\n')
    code.append(branch(cave + len(code) * 4, names['_current_proc'], True))
    code += assemble('str x0,[sp,#0x38]\n')
    platform = os.environ.get('MACOPEN_PLATFORM') == '1'
    getter = '_csproc_get_platform_binary' if platform else '_proc_getcsflags'
    code.append(branch(cave + len(code) * 4, names[getter], True))
    code += assemble('str x0,[sp,#40]\nldr x0,[sp,#0x38]\n')
    code.append(branch(cave + len(code) * 4, names['_proc_task'], True))
    if platform:
        code.append(branch(cave + len(code) * 4, names['_task_get_platform_binary'], True))
    else:
        code += assemble('movz x1,#0x6200\nmovk x1,#0xab1,lsl #16\nmovk x1,#0xfff0,lsl #32\nmovk x1,#0xffff,lsl #48\n')
        code.append(branch(cave + len(code) * 4, names['_IOTaskHasEntitlement'], True))
    code += assemble('mov w9,w0\nstr x9,[sp,#48]\nmov x0,x20\n')
code += assemble('''mov w9,w0
stp x9,x19,[sp]
ldp x9,x10,[sp,#0x40]
stp x9,x10,[sp,#16]
ldr x9,[sp,#0x50]
str x9,[sp,#32]
movz x0,#0x5e00
movk x0,#0xab1,lsl #16
movk x0,#0xfff0,lsl #32
movk x0,#0xffff,lsl #48
''')
code.append(branch(cave + len(code) * 4, names['_IOLog'], True))
if os.environ.get('MACOPEN_FLUSH_DELAY') == '1':
    # Complete MAC iteration first; never sleep while its policy-list busy hold is active.
    code += assemble('mov w0,#5000\n')
    code.append(branch(cave + len(code) * 4, names['_IOSleep'], True))
end = cave + len(code) * 4
code[skip] = 0xb4000000 | ((((end - (cave + skip * 4)) // 4) & 0x7ffff) << 5) | 19
code += assemble('mov x0,x19\nldp x19,x20,[sp,#0x60]\nldp x29,x30,[sp,#0x70]\nadd sp,sp,#0x80\nretab\n')
assert len(code) * 4 <= fmt - cave
for index, word in enumerate(code):
    struct.pack_into('<I', data, offset(cave) + index * 4, word)
text = b'MACOPEN pid %lld errno %lld cred %llx client %llx type %llx\n\0'
if os.environ.get('MACOPEN_IDENTITY') == '1':
    text = b'MACOPEN pid %lld errno %lld cred %llx client %llx type %llx cs %llx tc-ent %llx\n\0'
    if platform:
        text = b'MACOPEN pid %lld errno %lld cred %llx client %llx type %llx blob-platform %llx task-platform %llx\n\0'
    entitlement = b'com.apple.private.amfi.can-check-trust-cache\0'
    address = 0xfffffff00ab16200
    assert not any(data[offset(address):offset(address) + len(entitlement)])
    data[offset(address):offset(address) + len(entitlement)] = entitlement
assert len(text) <= 0x80
data[offset(fmt):offset(fmt) + len(text)] = text
struct.pack_into('<I', data, offset(site), branch(site, cave, True))
path.write_bytes(data)
print('PASS: MAC-open denial logging added; original policy called and original result returned')
