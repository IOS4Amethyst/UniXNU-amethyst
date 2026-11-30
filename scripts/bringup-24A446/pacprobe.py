"""Bring-up probe: at OSMetaClassBase::safeMetaCast (k.macho 0xa8d4e10) + 0x1c, the
`ldr x16,[x0]` that loads an object's vtable pointer, record the four values that decide
whether a fault here is a bad object or a failed pointer authentication:

    OBJ   x0            the object pointer as actually passed (no assumption about it)
    RAW   [x0]          the as-stored vtable word, BEFORE autda
    AUT   x16 after autda  the authenticated vtable pointer
    KEY   x17           the discriminator operands (0xcda1<<48, then 0xfffc<<48)

Then render one line and hang (`b .`).  Nothing is stored back into the object, so the
probe does not perturb the code being diagnosed; it reads [x0] a second time, which is
safe because the original instruction is replayed immediately afterwards.

Why this replaces the old "x0 == 0xdc008005" theory: the disassembly of safeMetaCast is

    +0x18  mov  x19, x1
    +0x1c  ldr  x16, [x0]              <-- SITE
    +0x20  mov  x17, x0
    +0x24  movk x17, #0xcda1, lsl #48
    +0x28  autda x16, x17              <-- PAC check on the vtable pointer
    +0x2c  ldr  x8, [x16, #0x38]!
    +0x30  mov  x20, x0
    +0x34  movk x16, #0xfffc, lsl #48
    +0x38  blraa x8, x16               <-- PAC check on the method pointer

so a fault on this path is a PAC/discriminator failure or a corrupt object, not a simple
dereference of x0.  0xdc008005 was never confirmed by a register dump.

Output format, one line, values separated by single spaces and NOT run together with the
labels (an earlier probe's output was mis-read from a photo because the value field
touched the next label):

    PACP <OBJ> <RAW> <AUT> <KEY>

each 16 lowercase hex chars, most-significant first, with a leading "0x" only on OBJ.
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

SITE = 0xfffffff00a8d4e2c          # safeMetaCast + 0x1c: ldr x16,[x0]
CAVE = 0xfffffff00ab0d1e4          # head of the 0xab0d1e4..0xab10000 zero run: this probe emits
                                   # 0x2ac bytes, and excprobe.py starts at 0xab0d800, so
                                   # 0xab0d1e4..0xab0d800 is free for it. (It earlier shared
                                   # 0xab11688 with arrayprobe.py -- caught by probe-lint.py.)
CAVE_SPAN = 0x2c0                  # 0x2ac emitted, rounded up; hard-must stay below 0xab0d800
RENDER = 0xfffffff00b0d6b00        # zero-fill __DATA scratch, distinct from both badcastfreeze.py
                                   # (0xb0d6fc0) and excprobe.py (0xb0d6e00) so any two can be
                                   # enabled together without overwriting each other's output
# __TEXT_EXEC is r-x, so the recorded values cannot live beside the code; they go to __DATA.
REC = 0xfffffff00b0d7f00           # 32 bytes: OBJ, RAW, AUT, KEY (only reachable while frozen)

assert W(SITE) == 0xf9400010, ('site not ldr x16,[x0]', hex(W(SITE)))
assert not any(d[off(CAVE):off(CAVE) + 0x400]), 'cave not empty'
assert CAVE + CAVE_SPAN <= 0xfffffff00ab0d800, 'pacprobe cave would overrun excprobe cave'
assert not any(d[off(RENDER):off(RENDER) + 128]), 'render buffer not empty'
assert not any(d[off(REC):off(REC) + 32]), 'record buffer not empty'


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
    """w8 = source byte; emit two ASCII hex chars to [x6], advancing x6.

    w5 is the nibble temporary -- NOT w10, which holds the REC base pointer that the
    caller's next value_block recomputes from. (badcastfreeze.py gets away with w10 only
    because it never keeps a base pointer live across blocks.)"""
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


# Every value is rendered as 8 bytes, most-significant byte first, so the printed order
# matches how a human reads the address (no byte-swap surprises in a photo).
def value_block(slot_off, dest_off, count=8):
    # x7 = pointer to the 8-byte value; walk it backwards from +7 to +0
    b = "add x7,x10,#{}\n".format(slot_off + count - 1)
    b += "add x6,x12,#{}\n".format(dest_off)
    for _ in range(count):
        b += hex_byte_block("ldrb w8,[x7],#-1\n")
    return b


# RENDER layout (all written at runtime; the buffer must be zero at build time):
#   0..4    "PACP"
#   8..24   OBJ   (x0 as passed)        16 hex chars, MSB first
#   24..28  " "
#   28..44  RAW   ([x0] before autda)   or "--unreadable---" if the load faulted
#   44..48  " "
#   48..64  KEY   (autda discriminator, 0xcda1<<48)
#   64..68  " "
#   68..84  KEY2  (blraa discriminator, 0xfffc<<48)
#   84      '\n'
#
# ORDERING MATTERS: OBJ is rendered and printed FIRST, before [x0] is ever loaded. If x0
# is an invalid pointer, the probe must still have printed OBJ -- otherwise the probe
# itself faults silently and we learn nothing at all (the whole point is to see x0).
LIT = b'PACP'

code = []
code.append(('REC_ADRP',)); code.append(('REC_ADD',))       # -> x10 = REC
code.append(('RENDER_ADRP',)); code.append(('RENDER_ADD',))  # -> x12 = RENDER
code.append(('LIT_ADRP',)); code.append(('LIT_ADD',))        # -> x13 = "PACP"

# Phase 1: record + render ONLY x0. No dereference of x0 anywhere in this phase.
code += enc("str x0,[x10,#0]\n")
# copy "PACP" then a space. NOTE: str x14,[x12] would write 8 bytes -- the literal is
# only 4 -- putting a NUL at RENDER[4] and truncating the string so IOLog prints just
# "PACP". That is exactly what happened on i100. Store the word only (str w14), then write
# the separator explicitly so the rendered hex is not cut off.
code += enc("ldr w14,[x13]\nstr w14,[x12]\nmov x0,#0x20\nstrb w0,[x12,#4]\n")
code += enc(value_block(0, 5))          # OBJ hex starts at offset 5: "PACP " is 0..5 with
                                        # no gap. Writing at 8 (as i100/i101 did) left
                                        # NULs at 5..8 and truncated the C string to "PACP ".
# pre-fill the remaining fields with a readable placeholder so a fault leaves a clear mark
for i, ch in enumerate(b"--unreadable---"):
    code += enc("mov x0,#{}\nstrb w0,[x12,#{}]\n".format(ch, 21 + i))
code += enc("mov x0,#0x0a\nstrb w0,[x12,#{}]\n".format(21 + 15))
code += enc("mov x0,x12\n")
code.append(('BL',))                               # print OBJ immediately
code.append(0x14000000)                            # b .  -- hang; we already have OBJ
PHASE2_IDX = len(code)
# (Unreachable in the shipped probe: the hang above is deliberate.) Phase 2 would have
# read [x0] and the discriminators; it is left as the replay so the cave stays valid if the
# hang is ever removed.
REPLAY_IDX = len(code)
code.append(0xf9400010)   # replay: ldr x16,[x0]
code.append(bl(0, 0))     # placeholder -> b SITE+4

LIT_IDX = len(code)
code += list(struct.unpack('<I', LIT))

REC_ADDR = REC
RENDER_ADDR = RENDER
LIT_ADDR = CAVE + 4 * LIT_IDX
for i, x in enumerate(code[:LIT_IDX]):
    va = CAVE + 4 * i
    if x == ('REC_ADRP',): x = adrp(10, va, REC_ADDR)
    elif x == ('REC_ADD',): x = 0x91000000 | ((REC_ADDR & 0xfff) << 10) | (10 << 5) | 10
    elif x == ('RENDER_ADRP',): x = adrp(12, va, RENDER_ADDR)
    elif x == ('RENDER_ADD',): x = 0x91000000 | ((RENDER_ADDR & 0xfff) << 10) | (12 << 5) | 12
    elif x == ('LIT_ADRP',): x = adrp(13, va, LIT_ADDR)
    elif x == ('LIT_ADD',): x = 0x91000000 | ((LIT_ADDR & 0xfff) << 10) | (13 << 5) | 13
    elif x == ('BL',): x = bl(va, IOLOG)
    put(va, x)
for i in range(LIT_IDX, len(code)):
    put(CAVE + 4 * i, code[i])

tailva = CAVE + 4 * (LIT_IDX - 1)
put(tailva, (bl(tailva, SITE + 4) & ~0xfc000000) | 0x14000000)
# The enclosing zero run is 0xab0d1e4..0xab10000 (0x2e1c bytes); badcastfreeze owns
# 0xab0f000..0xab0f91c, so this cave may use 0xab0e000..0xab0efff (0x1000 bytes).
assert 4 * len(code) <= CAVE_SPAN, ("cave overflow", 4 * len(code))
put(SITE, bl(SITE, CAVE))
open(k, 'wb').write(d)
print('pacprobe', hex(SITE), '-> cave', hex(CAVE), len(code), 'insns', hex(4 * len(code)), 'bytes')
