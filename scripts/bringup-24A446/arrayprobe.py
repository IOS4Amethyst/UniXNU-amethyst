"""Bring-up probe: capture the pointer-array element that the crashing link-walk dereferences.

The i103 exception-vector dump pinned the fault to

    pc 0xfffffff00a8d5ddc   ldr x21,[x21,#0x10]
    x21 0x0010000003f23480  (invalid)
    far 0x0010000003f23490  == x21 + 0x10

and `x21` was loaded six instructions earlier by

    ldr x21,[x8, x26, lsl #3]     ; x21 = pointer_array[x26]

where `x8 = [x23+0x298]` then `[x8+0x18]` and `x23 = 0xfffffff00af67000`. So the array SLOT is
what holds a non-pointer. This probe records the whole slice on the way in:

    NODE   x23                 the container
    DESC   [x23+0x298]         the descriptor whose +0x18 is the array base
    BASE   [DESC+0x18]         the array base
    IDX    x26                 the index used
    ELEM   [BASE + x26*8]      THE BAD SLOT
    W9     the 32-bit value the function branched on (see note)
    X21    the register the failing walk starts from

Note on `x21`: in the enclosing function the tag register is filled by `ldr w9,[x8,#8]`
(a 32-BIT load) and `mov x21,x9`, then compared against the 0xdc004005..0xdc004009 constant
family -- i.e. it is expected to hold a small tagged status value, not a pointer. Yet the same
register is later dereferenced as `[x21,#0x10]`. Recording W9 and ELEM together shows whether
the dereferenced `x21` is the tagged value or the array element, which decides whether the bug
is "wrong register used" or "array slot corrupted".

Site choice: we hook the `ldr x21,[x8,x26,lsl #3]` at 0xfffffff00a8d5d78 so every value is
still live and unmodified.  The original instruction is replayed by the cave, so the kernel's
behaviour is unchanged up to the print; then we hang so the line stays on screen (the kernel
would fault immediately afterwards anyway, and a clean rendered line beats a panic dump that
mixes in OCR-mangled registers).
"""
import os, struct, subprocess, re, sys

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
def off(va):
    """File offset of VA, or a clear error.

    Only the FIRST matching segment counts. An earlier version took a flat list index and
    raised IndexError on a miss, which is indistinguishable from an unrelated crash; and a
    miss here means the address is wrong, which is worth saying out loud. (There used to be a
    `[... for ... if ...][0]` one-liner here that was fine, but the failure mode of a wrong
    address deserves a named error, not a bare IndexError halfway through a patch run.)
    """
    for a, f, fs in segs:
        if a <= va < a + fs:
            return f + va - a
    raise ValueError('address {} is not file-backed'.format(hex(va)))


def W(va):
    return struct.unpack_from('<I', d, off(va))[0]


def put(va, x):
    """Write one 32-bit word. Refuses to write anything that is not a plain int.

    `code` mixes ints with placeholder strings like ('REC_ADRP',). If one of those reaches
    put(), struct.error is raised -- but the earlier failure (a dumper that wrote the whole
    image) came from a tuple being serialised. Check the type explicitly so a placeholder can
    never be mistaken for an instruction word.
    """
    if not isinstance(x, int):
        raise TypeError('put({}) got non-int {!r}'.format(hex(va), x))
    if not 0 <= x <= 0xffffffff:
        raise ValueError('put({}) got out-of-range word {!r}'.format(hex(va), x))
    struct.pack_into('<I', d, off(va), x)

names = {}
for l in subprocess.run(['llvm-nm', k], capture_output=True, text=True).stdout.splitlines():
    t = l.split()
    if len(t) == 3 and all(c in '0123456789abcdef' for c in t[0]):
        names.setdefault(t[2], int(t[0], 16))
IOLOG = names['_IOLog']

# HOOK the first DEREFERENCE of the array element, not the array load itself.
#
# The code around this site is a LOOP:
#
#   0xa8d5d64:  ldr  x8,  [x23, #0x298]     ; descriptor
#   0xa8d5d68:  ldr  w9,  [x8, #0x10]       ; count (32-bit)
#   0xa8d5d6c:  cmp  x26, x9
#   0xa8d5d70:  b.hs <exit>
#   0xa8d5d74:  ldr  x8,  [x8, #0x18]       ; array base
#   0xa8d5d78:  ldr  x21, [x8, x26, lsl #3] ; x21 = base[x26]
#   0xa8d5d7c:  ldr  x1,  [x21, #0x18]      ; <-- THIS faults when x21 is bad
#
# Hooking 0xa8d5d78 (the array load) and hanging recorded only iteration 0, which is healthy
# (IDX=0, ELEM a valid pointer) -- so it told us nothing about the fault. The fault happens on
# a LATER iteration. Hooking 0xa8d5d7c instead puts us one instruction after `x21` is loaded,
# at exactly the instruction that faults, with `x26` still holding the current index.
#
# The probe is CONDITIONAL: it prints and hangs only when `x21` is not kernel-shaped (top 17
# bits not all ones). The thousands of legitimate iterations pass straight through.
SITE = 0xfffffff00a8d5d7c          # ldr x1,[x21,#0x18]
RESUME = SITE + 4                  # where the cave rejoins on the benign path
# Free space, verified byte-by-byte against k.macho (probe-lint.py re-checks every build).
# The ONLY zero runs >= 0x300 in __TEXT_EXEC are, exactly:
#   0xab0d1e4..0xab10000   (0x2e1c)   <- pacprobe head, then excprobe
#   0xab11688..0xab14000   (0x2978)   <- panic screen at +0x78, lkcentrystash at 0xab12160
# plus four small stubs near 0x4d4xxx, all <= 0xc95 and already used by tcfix/stackshift.
# Everything at/after 0xab10000 up to 0xab11688 is NOT zero (3710 nonzero bytes).
#
# Run 1 is consumed as: pacprobe 0xab0d1e4..0xab0d4a4, then 0xab0d4a4..0xab0d800 (0x35c free),
# then excprobe 0xab0d800..0xab10000.
# Run 2 is consumed as: 0xab11688..0xab11700 (0x78 free) then the panic-screen cave
# 0xab11700..0xab13ff0, which patch-xnu-entry-probe-cave.py writes BEFORE any probe runs.
#
# So the largest gap available to this probe is 0x35c bytes.
CAVE = 0xfffffff00ab0d4c0
CAVE_SPAN = 0x340                  # 0xab0d4c0..0xab0d800, end exclusive at excprobe's cave
REC = 0xfffffff00b0d6800           # __DATA zero region; 0..0x2f recorded fields, 0x30..0x4f save area, 128 bytes
RENDER = 0xfffffff00b0d6d00        # __DATA zero region, hex-text buffer (distinct from others)
# The hex-digit table lives in __TEXT_EXEC right beside the cave (see HEX_A below), not in
# __DATA: the table is constant and this segment is already proven mapped, since the cave
# itself executes from it.

assert W(SITE) == 0xf9400ea1, ('site not ldr x1,[x21,#0x18]', hex(W(SITE)))
assert not any(d[off(CAVE):off(CAVE) + CAVE_SPAN]), 'cave not empty'
assert not any(d[off(REC):off(REC) + 128]), 'REC not empty'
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
    """Render `count` bytes of REC[slot_off..] as hex, MSB-first so it reads like an address.

    One instruction sequence renders ONE nibble, using a 16-byte hex-digit table at HEX:
    `ldrb w8,[x7],#-1` pulls the next byte; `lsr`/`and`/`ldrb`+`strb` emit each half.
    A table lookup replaces the compare/branch/select chain, which was ~12 instructions per
    byte; this is ~9 per byte and keeps a 16-digit field near 0x90 bytes.
    """
    b = "add x7,x10,#{}\n".format(slot_off + count - 1)
    for _ in range(count):
        b += "ldrb w8,[x7],#-1\n"          # next byte, high byte first
        b += "lsr w9,w8,#4\n"              # high nibble
        b += "ldrb w9,[x11,x9]\n"          # hex digit
        b += "strb w9,[x6],#1\n"
        b += "and w8,w8,#0xf\n"            # low nibble
        b += "ldrb w8,[x11,x8]\n"
        b += "strb w8,[x6],#1\n"
    return b


code = []
# Register plan for the cave body:
#   x10 = REC (record buffer), x11 = hex-digit table, x12 = RENDER, x13 = "ARRY" literal
#   x14/x15/x16 = scratch
#   x21 = live array element (do not touch: the replayed instruction dereferences it)
#   x26 = live loop index (do not touch: it is the IDX we want)
code.append(('REC_ADRP',)); code.append(('REC_ADD',))        # x10 = REC
code.append(('RENDER_ADRP',)); code.append(('RENDER_ADD',))  # x12 = RENDER
code.append(('LIT_ADRP',)); code.append(('LIT_ADD',))        # x13 = literal
code.append(('HEX_ADRP',)); code.append(('HEX_ADD',))        # x11 = hex-digit table

# ---- 0. PRESERVE the live registers we are about to clobber ---------------------------
# The render loop uses x8 and x9 as scratch, and x9 is the loop's array COUNT
# (`ldr w9,[x8,#0x10]` at 0xa8d5d64, still needed for `cmp x26,x9` on the NEXT iteration).
# x8 is the array base, reloaded each iteration, but preserve it too -- it is free.
# x0/x1 are live call arguments at the hook.
# REC is 64 zero bytes; the recorded fields live at 0..0x2f, so the save area is 0x30..0x5f.
code += enc("stp x8,x9,[x10,#0x30]\nstp x0,x1,[x10,#0x40]\n")

# ---- 1. guard: only report when x21 is NOT kernel-shaped -------------------------------
# Kernel pointers here are 0xfffffff0........ or 0xfffffff8........: the top 17 bits are all
# ones. Anything else (e.g. 0x0010000003f23480 from the panic dump) is the bad element we are
# hunting. `tbnz` tests one bit, so test bit 47 and bit 63 -- if either is clear, it is bogus.
#   tbnz x21,#47, BENIGN   ; sign bit of the address space
#   tbnz x21,#63, BENIGN
GUARD_IDX = len(code)
# tbnz cannot go through `enc()`: llvm-mc emits it with a pcrel_branch14 fixup rather than a
# resolved byte pattern, so the parser returns garbage and corrupts the whole code list.
# Emit the two words directly and patch the displacement later (TBNZ below).
#
# Encoding, verified by assembling `tbnz x21,#47,.+8` and reading the word back:
#   bits 31     b5   (the high bit of the 6-bit test position, ABOVE the opcode)
#   bits 30..25 0b110111 for tbnz (0b110110 for tbz)
#   bit  24     op   (0 for TBZ, 1 for TBNZ)
#   bits 23..19 b40  (the low 5 bits of the test position)
#   bits 18..5  imm14 (signed, in instructions)
#   bits 4..0   Rt
# The first version of this put b5 at bit 31 *in addition to* a mask that already included the
# opcode, so bit 47 landed in the register field and it assembled as `tbnz xzr,#0x20`.
def tbnz(rt, bit, disp=0):
    assert 0 <= bit < 64, bit
    imm14 = disp & 0x3fff
    return (0x37000000                                  # 0b110111 << 25, op=1
            | (((bit >> 5) & 1) << 31)                  # b5
            | ((bit & 0x1f) << 19)                      # b40
            | (imm14 << 5)                              # displacement
            | (rt & 0x1f))
code.append(tbnz(21, 47))     # x21 bit 47 clear -> not kernel-shaped
code.append(tbnz(21, 63))     # x21 bit 63 clear -> not kernel-shaped

# ---- 2. record the failing set ---------------------------------------------------------
# Only the three fields that get RENDERED are recorded; DESC and COUNT were being stored but
# never displayed, and the cave no longer has room for them (adding the save/restore block
# cost 0x30 bytes). Re-add them only if X21/IDX/BASE are all sane but the fault persists.
code += enc("str x21,[x10,#0]\n")                    # X21  -- the bad element itself
code += enc("str x26,[x10,#8]\n")                    # IDX  -- which iteration broke
code += enc("str x8,[x10,#16]\n")                    # BASE -- the array base as the site has it

# ---- 3. render "ARRY " + 6 fields, contiguous from offset 5 ---------------------------
# The FIRST field printed is X21, so the broken pointer is the leading value on screen.
# Three fields were the most that fit before; the guard lets us drop the per-iteration cost
# concern, but the cave size is fixed, so we print the three that matter most here (X21, IDX,
# BASE) and keep DESC/COUNT/NODE recorded in REC for a follow-up if needed.
LIT = b'ARRY'
code += enc("ldr w14,[x13]\nstr w14,[x12]\nmov x0,#0x20\nstrb w0,[x12,#4]\n")
body = ""
CUR = 5
for slot in (0, 8, 16):
    body += "add x6,x12,#{}\n".format(CUR)
    body += value_block(slot)
    CUR += 16
body += "mov x0,#0x0a\nstrb w0,[x12,#{}]\n".format(CUR)
body += "mov x0,x12\n"
code += enc(body)
code.append(('BL',))
code.append(0x14000000)      # b .  -- hang with the line on screen

# ---- 4. benign path: restore what we clobbered, replay the hooked instruction, rejoin ---
# This is the COMMON path -- it runs on every healthy iteration -- so it must be exactly
# equivalent to the original instruction plus nothing. Two things were wrong here before:
#   * the rejoin used `bl` (0x97...) instead of `b` (0x14...), pushing a bogus return
#     address into lr on every iteration;
#   * x8/x9/x0/x1 were left clobbered. x9 is the loop bound, so the loop then compared
#     against garbage and could walk off the end of the array -- which is a plausible
#     cause of the very fault we are chasing, i.e. the probe may have created its own bug.
BENIGN_IDX = len(code)
code += enc("ldp x8,x9,[x10,#0x30]\nldp x0,x1,[x10,#0x40]\n")
code.append(0xf9400ea1)      # replay: ldr x1,[x21,#0x18]
code.append(0x14000000)      # placeholder -> b RESUME (patched below; B, never BL)

LIT_IDX = len(code)
code += list(struct.unpack('<I', LIT))
REC_A, RENDER_A = REC, RENDER
LIT_A = CAVE + 4 * LIT_IDX
# Hex-digit table immediately after the 4-byte literal: '0'..'9' then 'a'..'f', 16 bytes,
# padded to a whole number of instructions.
HEX_A = LIT_A + 4
HEXTAB = b'0123456789abcdef'
HEX_WORDS = list(struct.unpack('<4I', HEXTAB))
code += HEX_WORDS
for i, x in enumerate(code[:LIT_IDX]):
    va = CAVE + 4 * i
    if x == ('REC_ADRP',): x = adrp(10, va, REC_A)
    elif x == ('REC_ADD',): x = 0x91000000 | ((REC_A & 0xfff) << 10) | (10 << 5) | 10
    elif x == ('RENDER_ADRP',): x = adrp(12, va, RENDER_A)
    elif x == ('RENDER_ADD',): x = 0x91000000 | ((RENDER_A & 0xfff) << 10) | (12 << 5) | 12
    elif x == ('LIT_ADRP',): x = adrp(13, va, LIT_A)
    elif x == ('LIT_ADD',): x = 0x91000000 | ((LIT_A & 0xfff) << 10) | (13 << 5) | 13
    elif x == ('HEX_ADRP',): x = adrp(11, va, HEX_A)
    elif x == ('HEX_ADD',): x = 0x91000000 | ((HEX_A & 0xfff) << 10) | (11 << 5) | 11
    elif x == ('BL',): x = bl(va, IOLOG)
    put(va, x)
for i in range(LIT_IDX, len(code)):
    put(CAVE + 4 * i, code[i])

# Retarget the two guard branches to the benign path (displacement is in instructions).
BENIGN_VA = CAVE + 4 * BENIGN_IDX
for idx, bit in enumerate((47, 63)):
    va = CAVE + 4 * (GUARD_IDX + idx)
    disp = (BENIGN_VA - va) >> 2
    assert -0x2000 <= disp < 0x2000, ('tbnz out of range', bit, disp)
    put(va, tbnz(21, bit, disp))

# Benign path rejoins at RESUME (one instruction past the hook point). Plain `b`, not `bl`:
# `bl` would write into x30/lr on every iteration and corrupt the caller's return address.
rejoin_va = CAVE + 4 * (BENIGN_IDX + 3)
put(rejoin_va, 0x14000000 | ((((RESUME - rejoin_va) >> 2) & 0x3ffffff)))
put(SITE, bl(SITE, CAVE))
assert 4 * len(code) <= CAVE_SPAN, ('cave overflow', 4 * len(code))
# Write atomically. Earlier runs left the input file replaced by a partially patched image when
# the script died mid-way, and every later "is the cave clean?" check then failed for the wrong
# reason. Build the bytes fully, verify the places we care about, then swap in one step.
assert d[off(SITE):off(SITE) + 4] == struct.pack('<I', bl(SITE, CAVE)), 'site patch missing'
assert d[off(CAVE):off(CAVE) + 4 * len(code)].count(0) < 4 * len(code), 'cave body not written'
tmp = k + '.tmp'
open(tmp, 'wb').write(d)
os.replace(tmp, k)
print('arrayprobe', hex(SITE), '-> cave', hex(CAVE), len(code), 'insns',
      hex(4 * len(code)), 'bytes; benign at', hex(BENIGN_VA), 'resume', hex(RESUME))
