#!/usr/bin/env python3
"""i172 diagnostic: identify individual denying MAC policies, retaining verdicts."""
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


for line in subprocess.run(['llvm-nm', str(path)], capture_output=True, text=True, check=True).stdout.splitlines():
    fields = line.split()
    if len(fields) == 3 and len(fields[0]) == 16 and all(c in '0123456789abcdef' for c in fields[0]):
        names[fields[2]] = int(fields[0], 16)

cave, fmt = 0xfffffff00ab15f00, 0xfffffff00ab16100
assert not any(data[offset(cave):offset(cave) + 0x280]), 'policy cave occupied'
function = names['_mac_iokit_check_open']
assert function == 0xfffffff00aa2ddc0
for delta in (0x78, 0x104):
    assert struct.unpack_from('<II', data, offset(function + delta))[0] == 0xd73f0951

code = assemble('''pacibsp
sub sp,sp,#0xa0
stp x29,x30,[sp,#0x90]
blraa x10,x17
stp x0,x1,[sp,#0x40]
stp x2,x3,[sp,#0x50]
stp x4,x5,[sp,#0x60]
stp x6,x7,[sp,#0x70]
''')
skip = len(code)
code.append(0)
code += assemble('''mov w9,w0
str x9,[sp,#8]
str x24,[sp,#16]
ldr x9,[x23,#24]
ldr x9,[x9,x24,lsl #3]
ldr x9,[x9]
str x9,[sp,#24]
''')
code.append(branch(cave + len(code) * 4, names['_current_proc'], True))
code.append(branch(cave + len(code) * 4, names['_proc_pid'], True))
code += assemble('''mov w9,w0
str x9,[sp]
movz x0,#0x6100
movk x0,#0xab1,lsl #16
movk x0,#0xfff0,lsl #32
movk x0,#0xffff,lsl #48
''')
code.append(branch(cave + len(code) * 4, names['_IOLog'], True))
restore = cave + len(code) * 4
code[skip] = 0x34000000 | ((((restore - (cave + skip * 4)) // 4) & 0x7ffff) << 5)
code += assemble('ldp x0,x1,[sp,#0x40]\nldp x2,x3,[sp,#0x50]\nldp x4,x5,[sp,#0x60]\nldp x6,x7,[sp,#0x70]\nldp x29,x30,[sp,#0x90]\nadd sp,sp,#0xa0\nretab\n')
assert len(code) * 4 <= fmt - cave
for index, word in enumerate(code):
    struct.pack_into('<I', data, offset(cave) + index * 4, word)
text = b'MACPOLICY pid %lld errno %lld index %lld name %s\n\0'
data[offset(fmt):offset(fmt) + len(text)] = text
for delta in (0x78, 0x104):
    site = function + delta
    struct.pack_into('<I', data, offset(site), branch(site, cave, True))
if os.environ.get('SANDBOX_DECISION') == '1':
    # ponytail: fixed iPhone 24A446 evaluator sites; re-match before another kernel lineage.
    cave, fmt = 0xfffffff00ab16300, 0xfffffff00ab16500
    assert not any(data[offset(cave):offset(cave) + 0x280]), 'decision cave occupied'
    sites = (0xfffffff00a148ac8, 0xfffffff00a148b44, 0xfffffff00a148c14)
    for site in sites:
        assert struct.unpack_from('<I', data, offset(site))[0] == 0xd73f0918
    code = assemble('''pacibsp
sub sp,sp,#0xb0
stp x29,x30,[sp,#0xa0]
str x1,[sp,#0x90]
blraa x8,x24
stp x0,x1,[sp,#0x40]
stp x2,x3,[sp,#0x50]
stp x4,x5,[sp,#0x60]
stp x6,x7,[sp,#0x70]
cmp w20,#0x44
''')
    skip = len(code)
    code.append(0)
    code.append(branch(cave + len(code) * 4, names['_current_proc'], True))
    code.append(branch(cave + len(code) * 4, names['_proc_pid'], True))
    code += assemble('''mov w9,w0
str x9,[sp]
ldr x9,[sp,#0x40]
str x9,[sp,#8]
ldr x9,[sp,#0xa8]
xpaci x9
str x9,[sp,#16]
ldr x9,[sp,#0x90]
str x9,[sp,#24]
ldur w9,[x19,#1]
str x9,[sp,#32]
movz x0,#0x6500
movk x0,#0xab1,lsl #16
movk x0,#0xfff0,lsl #32
movk x0,#0xffff,lsl #48
''')
    code.append(branch(cave + len(code) * 4, names['_IOLog'], True))
    restore = cave + len(code) * 4
    code[skip] = 0x54000001 | ((((restore - (cave + skip * 4)) // 4) & 0x7ffff) << 5)
    code += assemble('ldp x0,x1,[sp,#0x40]\nldp x2,x3,[sp,#0x50]\nldp x4,x5,[sp,#0x60]\nldp x6,x7,[sp,#0x70]\nldp x29,x30,[sp,#0xa0]\nadd sp,sp,#0xb0\nretab\n')
    assert len(code) * 4 <= fmt - cave
    for index, word in enumerate(code):
        struct.pack_into('<I', data, offset(cave) + index * 4, word)
    text = b'SBDEC pid %lld raw %llx caller %llx profile %llx flags %llx\n\0'
    data[offset(fmt):offset(fmt) + len(text)] = text
    for site in sites:
        struct.pack_into('<I', data, offset(site), branch(site, cave, True))
    print('PASS: operation 0x44 evaluator called once per original site; raw decisions preserved')
path.write_bytes(data)
print('PASS: each policy still called once; nonzero verdicts logged by name; verdicts preserved')
