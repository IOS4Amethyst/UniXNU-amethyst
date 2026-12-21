#!/usr/bin/env python3
"""Host test for gen-ioa2-bindings-d94.py on a synthetic kernel image: a 197-slot vtable with the compiled diversities, IOAudio2Family
functions behind it, a constructor that calls IOService's and stores the vtable pointer, and decoy functions. The real D94 kernelcache is
only on the build machine; this checks the matching and instruction decoding the generator does there."""
import importlib.util
import struct
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
spec = importlib.util.spec_from_file_location('gen', HERE / 'gen-ioa2-bindings-d94.py')
gen = importlib.util.module_from_spec(spec)
spec.loader.exec_module(gen)

BASE = 0xfffffff007004000
SIZE = 0x200000
BTI, PACIBSP, RET = 0xd503245f, 0xd503237f, 0xd65f03c0


class Image:
    def __init__(self):
        self.raw = bytearray(SIZE)
        self.fix = {}

    def offset(self, va, n):
        assert BASE <= va and va + n <= BASE + SIZE
        return va - BASE

    def put(self, va, word):
        struct.pack_into('<I', self.raw, va - BASE, word)

    def fixups(self):
        return self.fix


def bl(at, target, link=True):
    return (0x25 if link else 0x05) << 26 | ((target - at) // 4) & 0x3ffffff


def adrp(at, target, reg=8):
    pages = ((target & ~0xfff) - (at & ~0xfff)) >> 12
    return 0x90000000 | (pages & 3) << 29 | ((pages >> 2) & 0x7ffff) << 5 | reg


def add(imm, reg=8):
    return 0x91000000 | (imm & 0xfff) << 10 | reg << 5 | reg


def main():
    ipad = gen.parse_ipad_thunks((ROOT / 'drivers/NativeIOA2Audio/abi/ios27-24A446/IOAudio2Bindings.S').read_text())
    assert len(ipad) == 46, len(ipad)
    names = [n for n, _ in ipad if n.startswith('__ZN') and 'C2E' not in n and 'D2E' not in n]
    supers = [n for n, _ in ipad if n.startswith('_native_ioa2_super_')]
    assert len(names) + len(supers) + 2 == 46, (len(names), len(supers))
    # The compiled vtable: D1, D0, then our class's overrides and inherited entries under class-specific names, fillers elsewhere.
    compiled = [('__ZN16NativeIOA2DeviceD1Ev', 0x1111), ('__ZN16NativeIOA2DeviceD0Ev', 0x2222)]
    for i, n in enumerate(names):
        cls = '16NativeIOA2Device' if i % 2 else '14IOAudio2Device'
        compiled.append((n.replace('14IOAudio2Device', cls, 1), 0x3000 + i))
    while len(compiled) < gen.SLOTS:
        compiled.append((f'__ZN9IOService{len(str(len(compiled))) + 4}fill{len(compiled)}Ev', 0x5000 + len(compiled)))
    asm = '\t.globl\t' + gen.VTABLE + '\n' + gen.VTABLE + ':\n\t.quad\t0\n\t.quad\t__ZTI16NativeIOA2Device\n' + \
          ''.join(f'\t.quad\t{s}@AUTH(ia,{d},addr)\n' for s, d in compiled) + '\t.p2align\t3\n_next:\n'
    parsed = gen.parse_vtable(asm)
    assert parsed == compiled, 'vtable parse'
    assert gen.method_key('__ZNK16NativeIOA2Device17getIOEngineStatusEv') == 'K17getIOEngineStatusEv'

    img = Image()
    text = BASE + 0x10000
    data = BASE + 0x100000
    vt = data + 0x810
    service_c2 = BASE + 0x2000
    img.put(service_c2, BTI)
    fn = {}
    at = text + 0x1000
    for i in range(gen.SLOTS):
        img.put(at, BTI); img.put(at + 4, RET)
        fn[i] = at
        img.fix[vt + 8 * i] = (at, 1, 0, compiled[i][1], 1)
        at += 0x20
    # decoy vtable with one diversity off, and the word after the real one is plain data
    for i in range(gen.SLOTS):
        img.fix[data + 0x2000 + 8 * i] = (fn[i], 1, 0, compiled[i][1] ^ (1 if i == 100 else 0), 1)
    d2 = fn[0]
    # the constructor 0x70 before D2's block start: bti c; pacibsp; stp; mov; bl IOService C2; adrp; add; add; str; ret
    c2 = text + 0x1000 - 0x70
    seq = [BTI, PACIBSP, 0xa9bf7bfd, 0xaa0003f3, None, None, add(vt - 16 & 0xfff), add(16), 0xf9000268, RET]
    for k, w in enumerate(seq):
        if k == 4:
            w = bl(c2 + 16, service_c2)
        elif k == 5:
            w = adrp(c2 + 20, vt - 16)
        img.put(c2 + 4 * k, w)
    # a decoy that stores the vtable without calling IOService's constructor
    decoy = c2 - 0x40
    for k, w in enumerate([BTI, PACIBSP, None, add(vt & 0xfff), RET]):
        img.put(decoy + 4 * k, adrp(decoy + 8, vt) if w is None else w)

    # A subclass that adds no virtual method: the same 197 diversities, its own D2 and a few overrides, inherited entries shared. Its
    # constructor calls IOAudio2Device's (c2), not IOService's, so the generator must not take it.
    sub_vt = data + 0x4010
    sub_text = text + 0x20000
    sub_d2 = sub_text + 0x100
    img.put(sub_d2, BTI); img.put(sub_d2 + 4, RET)
    for i in range(gen.SLOTS):
        target = sub_d2 if i == 0 else fn[i]
        if i in (5, 9):
            target = sub_text + 0x200 + 0x20 * i
            img.put(target, BTI); img.put(target + 4, RET)
        img.fix[sub_vt + 8 * i] = (target, 1, 0, compiled[i][1], 1)
    sub_c2 = sub_d2 - 0x80
    for k, w in enumerate([BTI, PACIBSP, 0xa9bf7bfd, 0xaa0003f3, bl(sub_c2 + 16, c2), adrp(sub_c2 + 20, sub_vt - 16),
                           add(sub_vt - 16 & 0xfff), add(16), 0xf9000268, RET]):
        img.put(sub_c2 + 4 * k, w)
    vt_found, c2_found, d2_found, targets = gen.resolve(img, bytes(img.raw), compiled, ipad, service_c2)
    assert (vt_found, c2_found, d2_found) == (vt, c2, d2), (hex(vt_found), hex(c2_found), hex(d2_found))
    by = dict(targets)
    assert len(targets) == 46
    for i, n in enumerate(names):
        assert by[n] == fn[2 + i], n
    assert by['_native_ioa2_super_start'] == by['__ZN14IOAudio2Device5startEP9IOService']
    assert by['_native_ioa2_super_getIOEngineStatus'] == by['__ZNK14IOAudio2Device17getIOEngineStatusEv']
    text_out = gen.bindings_assembly(targets)
    assert text_out.count('\nIOA2_THUNK ') == 46 and '.macro IOA2_THUNK' in text_out
    print(f'PASS: synthetic image with a subclass vtable of the same layout: vtable, C2, D2 and {len(targets)} thunks found; bindings assembly written')


if __name__ == '__main__':
    main()
