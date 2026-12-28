#!/usr/bin/env python3
"""Bind drivers/SoftwareAES (NativeAES) to the original IOAESAccelerator of the iOS 27 (24A446) iPhone17,2 kernelcache.

UniXNU's scripts/data/native-aes-original-bindings.S holds the addresses of another kernelcache. Here the class is found by content, as in
gen-hid27-abi-d94.py: the only vtable whose authenticated entries carry, slot for slot, the diversities of the compiled NativeAES vtable and
whose next word is not an authenticated pointer (a subclass with more methods goes on). getMetaClass gives gMetaClass; the metaclass
initializer after it passes "IOAESAccelerator" and size 0x120; the constructor is the first function that calls the parent's constructor and
stores this vtable. Code is reached through one-branch thunks, gMetaClass by its address (collection slide 0).

Usage: bind-aes27-d94.py <XnuPrelink dir> <kernelcache.decompressed> <NativeAES.o> <out dir>   writes aes-bindings.S and aes-addresses.S
"""
import hashlib, struct, sys
from pathlib import Path
EXPECTED_SHA = 'fa07057bf34f33af1ec26681ad0c87c13e5aaa548a300740eddb0e92876e5f95'
CLASS = '16IOAESAccelerator'
BTI_C, PACIBSP = 0xd503245f, 0xd503237f


def require(ok, why):
    if not ok:
        raise SystemExit('bind-aes27-d94: ' + why)


def load_object(o):
    sections, symbols, p = [], [], 32
    for _ in range(struct.unpack_from('<I', o, 16)[0]):
        command, size = struct.unpack_from('<II', o, p)
        if command == 0x19:
            for k in range(struct.unpack_from('<I', o, p + 64)[0]):
                va, length, off, _, ro, rc = struct.unpack_from('<QQIIII', o, p + 72 + 80 * k + 32)
                sections.append((va, length, off, ro, rc))
        elif command == 2:
            so, count, st, _ = struct.unpack_from('<4I', o, p + 8)
            for i in range(count):
                x, kind, _, _, v = struct.unpack_from('<IBBHQ', o, so + 16 * i)
                symbols.append((o[st + x:o.index(b'\0', st + x)].decode(), v, kind))
        p += size
    return sections, symbols


def compiled_vtable(o, sections, symbols, name):
    va, entries, out = next(v for n, v, _ in symbols if n == name), {}, []
    for a, length, off, ro, rc in sections:
        if a <= va < a + length:
            for i in range(rc):
                where, bits = struct.unpack_from('<2I', o, ro + 8 * i)
                if bits >> 28 == 11:
                    word = struct.unpack_from('<Q', o, off + where)[0]
                    require(word >> 63 and word >> 48 & 1 and word >> 49 & 3 == 0, 'an entry of the compiled vtable is not signed as a method')
                    entries[a + where] = (symbols[bits & 0xffffff][0], word >> 32 & 0xffff)
    at = va + 16
    while at in entries:
        out.append(entries[at])
        at += 8
    return out


def main():
    prelink, kernelcache, obj, out = (Path(p) for p in sys.argv[1:])
    sys.path.insert(0, str(prelink))
    from kc_image import Image
    raw = kernelcache.read_bytes()
    require(hashlib.sha256(raw).hexdigest() == EXPECTED_SHA, 'not the reviewed D94 24A446 kernelcache')
    image, o = Image(raw), obj.read_bytes()
    sections, symbols = load_object(o)
    table = compiled_vtable(o, sections, symbols, '__ZTV9NativeAES')
    require(len(table) == 181, f'compiled vtable has {len(table)} slots, 181 reviewed (NATIVE_AES_DARWIN26=1)')
    auth = {a: v for a, v in image.fixups().items() if v[1] == 1}
    match = lambda a: all(a + 8 * i in auth and auth[a + 8 * i][3] == d for i, (_, d) in enumerate(table))
    found = [a for a in sorted(auth) if auth[a][3] == table[0][1] and match(a) and a + 8 * len(table) not in auth]
    require(len(found) == 1, f'{len(found)} vtables match')
    vt = found[0]
    word = lambda a: struct.unpack_from('<I', raw, image.offset(a, 4))[0]
    signed = lambda v, b: v - (1 << b) if v >> (b - 1) else v

    def address(a):   # adrp, add, optional second add, all in one register
        x = word(a)
        if x & 0x9f000000 != 0x90000000:
            return ()
        value, r = (a & ~0xfff) + signed(x >> 29 & 3 | (x >> 5 & 0x7ffff) << 2, 21) * 4096, x & 31
        got = []
        for k in (4, 8):
            y = word(a + k)
            if y & 0xffc003ff != 0x91000000 | r << 5 | r:
                break
            value += y >> 10 & 0xfff
            got.append(value)
        return tuple(got)

    meta = auth[vt + 56][0]
    require(word(meta) == BTI_C and word(meta + 12) == 0xd65f03c0 and len(address(meta + 4)) == 1, 'getMetaClass has another form')
    gmeta = address(meta + 4)[0]
    init = meta + 16
    require(word(init) == BTI_C and word(init + 36 - 4) == 0x52802403, 'the metaclass initializer does not pass size 0x120')
    name = address(init + 16)[0]
    at = image.offset(name, 17)
    require(raw[at:at + 17] == b'IOAESAccelerator\0', 'the metaclass initializer passes another name')
    parent = lambda a: a + signed(word(a) & 0x3ffffff, 26) * 4 if word(a) >> 26 == 0x25 else None
    ctors = [a for a in range(meta - 0x400, meta, 4)
             if word(a) == BTI_C and word(a + 4) == PACIBSP and parent(a + 16) and vt in address(a + 20)]
    require(ctors and len({parent(a + 16) for a in ctors}) == 1, f'{len(ctors)} constructors')
    d2 = auth[vt][0]
    require(word(d2) == BTI_C and word(d2 + 4) >> 26 == 5, 'the destructor is not a tail call')
    slot = {n: i for i, (n, _) in enumerate(table)}
    code, data = {}, {}
    for n in sorted({n for n, _, kind in symbols if kind == 1 and CLASS in n}):
        if n == f'__ZN{CLASS}10gMetaClassE':
            data[n] = gmeta
        elif n == f'__ZN{CLASS}C2EPK11OSMetaClass':
            code[n] = ctors[0]
        elif n == f'__ZN{CLASS}D2Ev':
            code[n] = d2
        else:
            require(n in slot, f'{n}: not a slot of the compiled vtable')
            code[n] = auth[vt + 8 * slot[n]][0]
            require(word(code[n]) == BTI_C, f'{n}: target does not start with bti c')
    require(len(data) == 1 and len(code) >= 3, 'the object does not use the original class')
    (out / 'aes-bindings.S').write_text('.text\n.p2align 2\n' + ''.join(f'.globl {n}\n{n}:\n bti c\n b {n}.original\n' for n in code))
    (out / 'aes-addresses.S').write_text(''.join(f'.globl {n}.original\n.set {n}.original, {v:#x}\n' for n, v in code.items()) +
                                         ''.join(f'.globl {n}\n.set {n}, {v:#x}\n' for n, v in data.items()))
    print(f'IOAESAccelerator on D94: vtable {vt:#x}, gMetaClass {gmeta:#x}, C2 {ctors[0]:#x}, D2 {d2:#x}; {len(code)} methods bound')


if __name__ == '__main__':
    main()
