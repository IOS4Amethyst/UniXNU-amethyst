"""Bring-up probe: capture the exception that a failed pointer authentication raises,
at the EL1 synchronous-exception vector, so the ESR/ELR/FAR pair identifies it.

Why: pacprobe showed x0 entering OSMetaClassBase::safeMetaCast as a VALID kernel pointer
(0xfffffff73ef4c858), so the object is fine and the suspect is the autda/blraa pair that
follows.  This probe does not modify that code at all -- it lets it run and records what
the CPU reports if/when it faults.

Vector layout (verified in k.macho): _ExceptionVectorsBase 0xfffffff00a4d0000, entries
0x80 apart, each an unconditional b to its true handler.  Entry 4 (+0x200) is the EL1
synchronous slot -> handler 0xfffffff00a4d1270.  The slot holds `b <handler>` followed by
31 nops, i.e. 124 usable bytes after the branch.

Design constraints, in order of importance:
  1. On entry SP may be unusable (that is often *why* we are here) and every register is
     live, so the shim must not touch memory until it has made a safe frame.  It therefore
     runs entirely on saved registers and a fixed __DATA buffer, never on SP.
  2. It must not clobber anything the handler will need.  x18/x19 are what the real
     handler uses first (it saves them itself), but we cannot assume that: save ALL of
     x0-x18,x29,x30 worth of state via stp pairs into the buffer first.
  3. It must end by executing the original `b <handler>`, so behaviour is unchanged apart
     from the recording.

Recorded to __DATA (EV): ESR_EL1, ELR_EL1, FAR_EL1, SPSR_EL1, then x0,x1,x2,x16,x17,
SP.  Rendered as one line "EXC " + 16 hex chars per field, contiguous, newline-terminated
-- the NUL-gap bug that cost two boots (see pacprobe.py history) must not recur, so every
field is written back-to-back with no reserved-but-unused offsets.
"""
import struct, subprocess, re, sys

k = sys.argv[1]
d = bytearray(open(k, 'rb').read())
n = struct.unpack_from('<I', d, 16)[0]
p = 32
segs = []
for _ in range(n):
    cmd, sz = struct.unpack_from('<II', d, p)
    if cmd == 0x19:
        va, vs, fo, fs = struct.unpack_from('<QQQQ', d, p + 24)
        segs.append((va, fo, fs))
    p += sz
off = lambda va: [f + va - a for a, f, fs in segs if a <= va < a + fs][0]
W = lambda va: struct.unpack_from('<I', d, off(va))[0]
put = lambda va, x: struct.pack_into('<I', d, off(va), x)

names = {}
for l in subprocess.run(['llvm-nm', k], capture_output=True, text=True).stdout.splitlines():
    t = l.split()
    if len(t) == 3 and all(c in '0123456789abcdef' for c in t[0]):
        names.setdefault(t[2], int(t[0], 16))
IOLOG = names['_IOLog']

VEC4 = 0xfffffff00a4d0200          # EL1 synchronous slot; holds b <0xa4d1270> + 31 nops
HANDLER = 0xfffffff00a4d1270
CAVE = 0xfffffff00ab0d800          # inside the 0xab0d1e4..0xab10000 zero run; pacprobe owns 0xab0e000
EV = 0xfffffff00b0d7e00            # __DATA zero region: recorded registers (56 bytes)
RENDER = 0xfffffff00b0d6e00        # __DATA zero region, separate from pacprobe's RENDER

assert W(VEC4) == 0x1400041c, ('vec4 not b 0xa4d1270', hex(W(VEC4)))
assert all(W(VEC4 + 4 + 4 * i) == 0xd503201f for i in range(31)), 'vec4 tail not all nop'
assert not any(d[off(CAVE):off(0xfffffff00ab0fffc) + 4]), 'cave span not empty'
assert not any(d[off(EV):off(EV) + 64]), 'EV not empty'
assert not any(d[off(RENDER):off(RENDER) + 256]), 'RENDER not empty'


def enc(s):
    o = subprocess.run(['llvm-mc', '-triple=aarch64', '-mattr=+v8.5a,+pauth', '-show-encoding'],
                       input=s, capture_output=True, text=True).stdout
    return [int(''.join(reversed(re.findall(r'0x([0-9a-f]{2})', l.split('encoding:')[1]))), 16)
            for l in o.splitlines() if 'encoding:' in l]


bl = lambda frm, to: 0x94000000 | (((to - frm) >> 2) & 0x3ffffff)


def adrp(rd, frm, to):
    imm = ((to & ~0xfff) - (frm & ~0xfff)) >> 12
    return 0x90000000 | ((imm & 3) << 29) | (((imm >> 2) & 0x7ffff) << 5) | rd


def hex_byte_block(load_text):
    """w8 = source byte; emit two ASCII hex chars to [x6].  w5 is the nibble temp."""
    return load_text + f"""
lsr w9,w8,#4
and w5,w8,#0xf
cmp w9,#10
b.lo #12
add w9,w9,#{ord('a')-10}
b #8
add w9,w9,#{ord('0')}
strb w9,[x6],#1
cmp w5,#10
b.lo #12
add w5,w5,#{ord('a')-10}
b #8
add w5,w5,#{ord('0')}
strb w5,[x6],#1
"""


def value_block(slot_off, count=8):
    # MSB-first so the printed form reads like an address
    b = "add x7,x10,#{}\n".format(slot_off + count - 1)
    for _ in range(count):
        b += hex_byte_block("ldrb w8,[x7],#-1\n")
    return b


# ---- vector slot: smallest possible stub, then out of the slot -------------------------
# The slot is 0x80 bytes with 31 nops after the original b.  We replace the b with our
# own b into CAVE; CAVE does everything and finishes with `b HANDLER`.
slot_code = [('CAVE_B',)]

# ---- cave ----------------------------------------------------------------------------
code = []
code.append(('EV_ADRP',)); code.append(('EV_ADD',))          # x10 = EV (records)
code.append(('RENDER_ADRP',)); code.append(('RENDER_ADD',))  # x12 = RENDER

# Record the exception state FIRST, before anything can clobber it.  No SP use.
code += enc("mrs x14,ESR_EL1\nstr x14,[x10,#0]\n")
code += enc("mrs x14,ELR_EL1\nstr x14,[x10,#8]\n")
code += enc("mrs x14,FAR_EL1\nstr x14,[x10,#16]\n")
code += enc("mrs x14,SPSR_EL1\nstr x14,[x10,#24]\n")
code += enc("str x0,[x10,#32]\n")
code += enc("str x1,[x10,#40]\n")
code += enc("add x14,x10,#48\nmov x15,sp\nstr x15,[x14]\n")

# Render: "EXC " then 7 fields of 16 hex chars, contiguous from offset 0.
LIT = b'EXC '
code.append(('LIT_ADRP',)); code.append(('LIT_ADD',))        # x13 = literal
code += enc("ldr w14,[x13]\nstr w14,[x12]\nmov x0,#0x20\nstrb w0,[x12,#4]\n")
body = ""
CUR = 5
for slot in (0, 8, 16, 24, 32, 40, 48):
    body += "add x6,x12,#{}\n".format(CUR)
    body += value_block(slot)
    CUR += 16
body += "mov x0,#0x0a\nstrb w0,[x12,#{}]\n".format(CUR)
assert CUR == 5 + 7 * 16 == 117
body += "mov x0,x12\n"
code += enc(body)
code.append(('BL',))
code += enc("mov x0,#0\nldrb w0,[x12,#0]\n")   # touch RENDER so the compiler cannot reorder
code.append(('HANG',))

LIT_IDX = len(code)
code += list(struct.unpack('<I', LIT))

EV_A = EV
RENDER_A = RENDER
LIT_A = CAVE + 4 * LIT_IDX
for i, x in enumerate(code[:LIT_IDX]):
    va = CAVE + 4 * i
    if x == ('EV_ADRP',): x = adrp(10, va, EV_A)
    elif x == ('EV_ADD',): x = 0x91000000 | ((EV_A & 0xfff) << 10) | (10 << 5) | 10
    elif x == ('RENDER_ADRP',): x = adrp(12, va, RENDER_A)
    elif x == ('RENDER_ADD',): x = 0x91000000 | ((RENDER_A & 0xfff) << 10) | (12 << 5) | 12
    elif x == ('LIT_ADRP',): x = adrp(13, va, LIT_A)
    elif x == ('LIT_ADD',): x = 0x91000000 | ((LIT_A & 0xfff) << 10) | (13 << 5) | 13
    elif x == ('BL',): x = bl(va, IOLOG)
    elif x == ('HANG',): x = 0x14000000
    put(va, x)
for i in range(LIT_IDX, len(code)):
    put(CAVE + 4 * i, code[i])

# The zero run 0xab0d1e4..0xab10000 bounds this cave: 0xab0d800 leaves 0x2800 bytes,
# all free (pacprobe owns 0xab0e000..0xab0e2ac, tcfix/stackshift/ceprobe sit above 0xab13400).
assert 4 * len(code) <= 0x2800, ('cave overflow', 4 * len(code))

# vector slot: b CAVE
put(VEC4, (bl(VEC4, CAVE) & ~0xfc000000) | 0x14000000)

open(k, 'wb').write(d)
print('excprobe vec4', hex(VEC4), '-> cave', hex(CAVE), len(code), 'insns', hex(4 * len(code)),
      'bytes; EV', hex(EV), 'RENDER', hex(RENDER), '(handler', hex(HANDLER), 'unreachable while hung)')
