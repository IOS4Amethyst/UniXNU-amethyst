#!/usr/bin/env python3
"""i147-only diagnostic: let delivered exceptions run; freeze at sync, with caller LR.

This does not identify a fatal exception automatically. A sync caller must be resolved
before calling it an exit path. Run on a copy of the extracted i147 kernel.
"""
import pathlib
import struct
import subprocess
import sys
import tempfile

path = pathlib.Path(sys.argv[1])
data = bytearray(path.read_bytes())
segments, symbols = [], {}
cursor = 32
for _ in range(struct.unpack_from('<I', data, 16)[0]):
    command, size = struct.unpack_from('<II', data, cursor)
    if command == 0x19:
        segments.append(struct.unpack_from('<QQQQ', data, cursor + 24))
    cursor += size


def offset(address):
    return next(fo + address - va for va, _, fo, size in segments
                if va <= address and address + 4 <= va + size)


def word(address):
    return struct.unpack_from('<I', data, offset(address))[0]


for line in subprocess.run(['llvm-nm', str(path)], capture_output=True, text=True, check=True).stdout.splitlines():
    fields = line.split()
    if len(fields) == 3 and len(fields[0]) == 16 and all(c in '0123456789abcdef' for c in fields[0]):
        symbols[fields[2]] = int(fields[0], 16)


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
    assert len(blob) % 4 == 0
    return list(struct.unpack('<%dI' % (len(blob) // 4), blob))


base, syncbase, fmt, syncfmt = 0xfffffff00ab12cc0, 0xfffffff00ab12dc0, 0xfffffff00ab12ec0, 0xfffffff00ab12f10
triage, sync = symbols['_exception_triage'], symbols['_sync']
assert triage == 0xfffffff00a3936bc and word(triage + 4) == branch(triage + 4, base), 'not i147 triage hook'
assert word(triage + 8) == 0xa90667fa and word(sync + 4) == 0xa9bf7bfd


def address(rd, target):
    return assemble('movz x%d,#%d\n' % (rd, target & 65535) +
                    ''.join('movk x%d,#%d,lsl #%d\n' % (rd, (target >> shift) & 65535, shift)
                            for shift in (16, 32, 48)))


save = 'sub sp,sp,#0x90\nstp x29,x30,[sp,#0x80]\nstp x0,x1,[sp,#0x30]\nstp x2,x3,[sp,#0x40]\nstp x4,x5,[sp,#0x50]\nstp x6,x7,[sp,#0x60]\n'
restore = 'ldp x0,x1,[sp,#0x30]\nldp x2,x3,[sp,#0x40]\nldp x4,x5,[sp,#0x50]\nldp x6,x7,[sp,#0x60]\nldp x29,x30,[sp,#0x80]\nadd sp,sp,#0x90\n'
code = assemble(save + 'str x0,[sp]\nldr x9,[x1]\nstr x9,[sp,#8]\nstr xzr,[sp,#16]\ncmp w2,#2\nb.lt 1f\nldr x9,[x1,#8]\nstr x9,[sp,#16]\n1:\n')
code.append(branch(base + len(code) * 4, symbols['_current_thread'], True))
code.append(branch(base + len(code) * 4, symbols['_get_user_regs'], True))
code += assemble('ldr x9,[x0,#0x108]\nldr x10,[x0,#0xf8]\nstp x9,x10,[sp,#24]\n')
code += address(0, fmt)
code.append(branch(base + len(code) * 4, symbols['_IOLog'], True))
code += assemble(restore)
code.append(0xd102c3ff)  # replay triage's displaced sub sp,sp,#0xb0
code.append(branch(base + len(code) * 4, triage + 8))
assert len(code) * 4 <= syncbase - base
sync_code = assemble('sub sp,sp,#0x30\nmov x9,x30\nxpaci x9\n')
sync_code += address(10, 0xfffffff007004000)
sync_code += assemble('sub x9,x9,x10\nstr x9,[sp]\n') + address(0, syncfmt)
sync_code.append(branch(syncbase + len(sync_code) * 4, symbols['_IOLog'], True))
sync_code.append(0x14000000)
assert len(sync_code) * 4 <= fmt - syncbase
data[offset(base):offset(base) + 0x2e0] = bytes(0x2e0)
for start, instructions in ((base, code), (syncbase, sync_code)):
    for index, instruction in enumerate(instructions):
        struct.pack_into('<I', data, offset(start) + index * 4, instruction)
for start, text, room in ((fmt, b'DELIVER exc %llx c0 %llx c1 %llx pc %llx lr %llx\n\0', syncfmt - fmt),
                          (syncfmt, b'SYNCSTOP caller-offset %llx (diagnostic freeze)\n\0', 0x90)):
    assert len(text) <= room
    data[offset(start):offset(start) + len(text)] = text
struct.pack_into('<I', data, offset(sync + 4), branch(sync + 4, syncbase))
for name in ('_unix_syscall', '_mach_syscall'):
    hook = symbols[name]
    assert word(hook) >> 26 == 5, 'syscall trace hook missing'
    struct.pack_into('<I', data, offset(hook), 0xd503237f)
path.write_bytes(data)
print('PASS: exceptions continue; syscall spam disabled; sync prints caller then freezes')
