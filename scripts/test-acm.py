#!/usr/bin/env python3
"""The credential manager's store (package/acm/AcmStore.c) on the host, driven through ctypes with the requests iOS 27.0.1 sends.
Passcodes are encrypted here with the cryptography package, not with the code under test. Uses address and undefined sanitizers when
CC can (python then needs libasan preloaded: this script restarts itself with it)."""
import ctypes, os, struct, subprocess, sys, tempfile
from pathlib import Path
from cryptography.hazmat.primitives import hashes
from cryptography.hazmat.primitives.ciphers.aead import AESGCM
from cryptography.hazmat.primitives.kdf.hkdf import HKDF

here = Path(__file__).resolve().parent.parent / 'package/acm'
CC = os.environ.get('CC', 'cc')
asan = subprocess.run([CC, '-print-file-name=libasan.so'], capture_output=True, text=True).stdout.strip()
if '/' in asan and 'libasan' not in os.environ.get('LD_PRELOAD', ''):
    os.execve(sys.executable, [sys.executable, *sys.argv], dict(os.environ, LD_PRELOAD=asan, ASAN_OPTIONS='detect_leaks=0'))
work = tempfile.TemporaryDirectory()
lib = Path(work.name) / 'acm.so'
subprocess.run([CC, '-std=c11', '-O1', '-g', '-Wall', '-Wextra', '-Werror', '-DACM_HOST_TEST', '-shared', '-fPIC', '-I', here,
                *(['-fsanitize=address,undefined', '-fno-sanitize-recover=all'] if '/' in asan else []), here / 'AcmStore.c', '-o', lib], check=True)
acm = ctypes.CDLL(str(lib))
RANDOM = ctypes.CFUNCTYPE(ctypes.c_bool, ctypes.c_void_p, ctypes.c_size_t)
random_ok = True
@RANDOM
def random(dst, n):
    if random_ok: ctypes.memmove(dst, os.urandom(n), n)
    return random_ok

store = ctypes.create_string_buffer(1 << 20)      # larger than AcmStore, checked below
acm.acm_store_init(store, random)
now = 1000
def cmd(op, payload=b'', room=4096):
    data = struct.pack('<IB3x', 1, op) + payload
    src = (ctypes.c_uint8 * len(data)).from_buffer_copy(data)         # exact size: reading past it is an error
    out = (ctypes.c_uint8 * max(room, 1))()
    size = ctypes.c_size_t(room)
    rc = acm.acm_store_command(store, ctypes.c_uint64(now), src, ctypes.c_size_t(len(data)), out if room else None, ctypes.byref(size))
    assert size.value <= room and (rc == 0 or size.value == 0)
    return rc, bytes(out[:size.value])
def good(*a, **k):
    rc, out = cmd(*a, **k)
    assert rc == 0, rc
    return out
def new(op=0x24): return good(op)[:16]
def param(version=2): return struct.pack('<III', 1, 0x0e, 1) + bytes([version])
def set_data(h, kind, data, params=b''): return cmd(0x28, h + struct.pack('<II', kind, len(data)) + data + params)[0]
def get_data(h, kind, size_only=0, room=4096, params=b''): return cmd(0x29, h + struct.pack('<IB', kind, size_only) + params, room)
def passcode(h, cap=128):
    out, n = (ctypes.c_uint8 * cap)(), ctypes.c_size_t(99)
    rc = acm.acm_store_passcode(store, h, out, ctypes.c_size_t(cap), ctypes.byref(n))
    return rc, bytes(out[:n.value])
def mark(h): return acm.acm_store_mark_verified(store, ctypes.c_uint64(now), h)
def policy(h, name): 
    out = good(0x03, h + name.encode() + b'\0' + bytes(8))
    satisfied, kind, state, _, size = struct.unpack_from('<5I', out)
    assert len(out) == 24 and kind == 1 and size == 4 and (state == 2) == bool(satisfied)
    return satisfied
def key_of(h, seed): return HKDF(hashes.SHA256(), 32, salt=h, info=b'acm_transport').derive(seed)
def decrypt(h, seed, blob):
    assert blob[0] == 2
    return AESGCM(key_of(h, seed)).decrypt(blob[1:17], blob[17:], None)
def encrypt(h, seed, text):
    key = key_of(h, seed)
    iv = os.urandom(16)
    return b'\2' + iv + AESGCM(key).encrypt(iv, text, None)

INVALID, NO_MEMORY, NOTHING, OVERFLOW = -3, -4, -7, -16
UNSUPPORTED, DENIED = 0xe00002c7 - (1 << 32), 0xe00002e2 - (1 << 32)
# handles: random, all different, the three ways to make one, the two ways to open one
handles = [new() for _ in range(20)]
assert len(set(handles)) == 20 and len({h[:8] for h in handles}) == 20
assert len(good(0x01)) == 17 and len(good(0x34)) == 21
h = handles[0]
assert good(0x25, h) == bytes([1, 0, 0, 0, 0, 1, 0, 0, 0]) and good(0x12, h) == bytes([1, 0, 0, 0, 0])
assert cmd(0x25, bytes(16))[0] == INVALID and cmd(0x13, h)[0] == 0 and cmd(0x25, h[:15])[0] == INVALID
# an empty context means an empty passcode; an unknown one is refused
assert passcode(h) == (0, b'') and passcode(bytes(16))[0] == INVALID
# typed codes: types 5 (not readable) and 7, encrypted with the context's seed
rc, seed = get_data(h, 13)
assert rc == 0 and len(seed) == 32 and get_data(h, 13)[1] == seed and get_data(handles[1], 13)[1] != seed
assert get_data(h, 13, 1)[1] == struct.pack('<I', 32) and get_data(h, 13, room=31)[0] == OVERFLOW
assert set_data(h, 13, bytes(32)) == DENIED and get_data(h, 13)[1] == seed
for kind in (5, 7):
    for text in (b'1', b'1234', b'123456', 'påsscode'.encode(), b'x' * 128):
        blob = encrypt(h, seed, text)
        assert set_data(h, kind, blob, param()) == 0 and passcode(h) == (0, text)
        assert get_data(h, kind, params=param()) == ((0, blob) if kind == 7 else (DENIED, b''))
        # profiled reads it as text: no parameters, or encoding 0 (kaud149: it got the encrypted bytes and aborted with 'nil argument')
        none = struct.pack('<I', 0)
        for params in (b'', none, param(0)):
            assert get_data(h, kind, params=params) == ((0, text) if kind == 7 else (DENIED, b''))
            assert get_data(h, kind, 1, params=params) == ((0, struct.pack('<I', len(text))) if kind == 7 else (DENIED, b''))
        if kind == 7:
            assert get_data(h, 7, room=len(text)) == (0, text) and get_data(h, 7, room=len(text) - 1)[0] == OVERFLOW
            assert get_data(h, 7, 1, params=param())[1] == struct.pack('<I', len(blob)) and get_data(h, 7, params=param(9))[0] == INVALID
            # stored as text (ManagedConfiguration does), wanted encrypted (LocalAuthentication does)
            assert set_data(h, 7, text) == 0 and get_data(h, 7) == (0, text) and get_data(h, 7, 1, params=param())[1] == struct.pack('<I', len(text) + 33)
            one, two = (get_data(h, 7, params=param())[1] for _ in range(2))
            assert decrypt(h, seed, one) == decrypt(h, seed, two) == text and one != two and passcode(h) == (0, text)
            assert get_data(h, 7, params=param(), room=len(text) + 32)[0] == OVERFLOW
            fresh = new(); assert set_data(fresh, 7, text) == 0 and decrypt(fresh, get_data(fresh, 13)[1], get_data(fresh, 7, params=param())[1]) == text
            made = new(); assert set_data(made, 7, text) == 0
            blob2 = get_data(made, 7, params=param())[1]; assert decrypt(made, get_data(made, 13)[1], blob2) == text
            assert cmd(0x02, fresh)[0] == 0 and cmd(0x02, made)[0] == 0 and set_data(h, kind, blob, param()) == 0
    assert get_data(h, 12 - kind)[0] == (DENIED if kind == 7 else NOTHING)      # the other type was cleared
    # damaged, for another context, unknown encoding: refused, never taken as the passcode itself
    bad = bytearray(encrypt(h, seed, b'1234')); bad[20] ^= 1
    assert set_data(h, kind, bytes(bad), param()) == 0 and passcode(h) == (INVALID, b'') and get_data(h, kind) == (INVALID if kind == 7 else DENIED, b'')
    assert set_data(h, kind, encrypt(handles[1], seed, b'1234'), param()) == 0 and passcode(h) == (INVALID, b'')
    assert set_data(h, kind, b'1234', param(9)) == INVALID and set_data(h, kind, b'1234', param(1)) == INVALID
    # not encoded (0): what -[LACACMHelper setData:type:encoded:error:] sends for an empty passcode; Settings aborts when it is refused
    assert set_data(h, kind, encrypt(h, seed, b'1234'), param()) == 0 and set_data(h, kind, b'', param(0)) == 0 and passcode(h) == (0, b'')
    assert get_data(h, kind)[0] == (NOTHING if kind == 7 else DENIED)
    assert set_data(h, kind, b'1234', param(0)) == 0 and passcode(h) == (0, b'1234')
    assert set_data(h, kind, b'\2' + b'z' * 40, param(0)) == 0 and passcode(h) == (0, b'\2' + b'z' * 40)      # never decrypted by its looks
    assert set_data(h, kind, b'') == 0 and passcode(h) == (0, b'')              # setCredential:nil
    assert set_data(h, kind, encrypt(h, seed, b'y' * 128), param()) == 0 and passcode(h, 127)[0] == INVALID
assert set_data(h, 7, b'') == 0 and get_data(h, 7)[0] == NOTHING and get_data(h, 7 | 1 << 16)[0] == NOTHING
h2 = new()
assert set_data(h2, 5, encrypt(h2, bytes(32), b'1234'), param()) == 0 and passcode(h2)[0] == INVALID    # no seed was asked for
assert set_data(h2, 1, b'plain') == 0 and passcode(h2) == (0, b'plain')
# the plain passcode's length and kind for the log, and nothing of the code
h3, row3 = new(), ctypes.create_string_buffer(400)
seed3 = good(0x29, h3 + struct.pack('<IB', 13, 0))
for code, mark3 in ((b'482913', b' plain=6d '), (b'48291a', b' plain=6 '), (b'482913\0', b' plain=7z ')):
    assert set_data(h3, 7, encrypt(h3, seed3, code), param()) == 0 and get_data(h3, 7) == (0, code)
    acm.acm_store_row(store, row3, ctypes.c_size_t(400))
    assert mark3 in row3.value + b' ' and b'4829' not in row3.value, row3.value
assert cmd(0x02, h3)[0] == 0
# only the keystore's mark satisfies a policy, for the passcode only, for five minutes, until a new code is typed
assert not policy(h, 'DeviceOwnerAuthentication') and mark(bytes(16)) == INVALID and mark(h) == 0
assert policy(h, 'DeviceOwnerAuthentication') and not policy(handles[1], 'DeviceOwnerAuthentication')
# Changing the passcode or turning it off: the checked passcode is enough for exactly this name, and only for the context it was checked for.
assert policy(h, 'BiometricRatchetAuthentication') and not policy(handles[1], 'BiometricRatchetAuthentication')
assert not policy(h, 'BiometricRatchetAuthenticationX') and not policy(h, 'BiometricRatchet')
for name in ('DeviceOwnerAuthenticationWithBiometrics', 'DeviceOwnerAuthenticationWithWatch', 'TouchIdEnrollment', 'DoublePressAndBio', 'HumanPresence', ''):
    assert not policy(h, name), name
assert good(0x04, h + struct.pack('<II', 1, 0)) == struct.pack('<I', 1) and good(0x04, h + struct.pack('<II', 3, 0)) == bytes(4)
now += 300; assert policy(h, 'DeviceOwnerAuthentication')
now += 1; assert not policy(h, 'DeviceOwnerAuthentication') and not policy(h, 'BiometricRatchetAuthentication')
for undo in (lambda: set_data(h, 5, b''), lambda: cmd(0x09, h + struct.pack('<II', 2, 0))[0], lambda: cmd(0x06, h)[0]):
    assert mark(h) == 0 and policy(h, 'DeviceOwnerAuthentication') and undo() == 0 and not policy(h, 'DeviceOwnerAuthentication')
# nobody outside the keystore can add a passcode credential
for op in (0x05, 0x0f):
    assert cmd(op, h + struct.pack('<I', 2) + bytes(0x88))[0] == UNSUPPORTED and not policy(h, 'DeviceOwnerAuthentication')
# the ratchet's status: not armed; nothing else of the secure processor
status = h + struct.pack('<5I', 0, 12, 1, 2, 0)
out = good(0x33, status, room=0x400)
assert out == struct.pack('<I', 0x200) + bytes(0x200) and cmd(0x33, status, room=0x203)[0] == OVERFLOW
assert cmd(0x33, h + struct.pack('<5I', 0, 12, 1, 3, 0))[0] == UNSUPPORTED and cmd(0x33, status + b'\0')[0] == UNSUPPORTED
# environment, feature question, unknown commands, short and wild requests
assert cmd(0x19, struct.pack('<I', 5))[0] == NOTHING and cmd(0x2c, struct.pack('<I', 5) + b'abc')[0] == 0 and good(0x19, struct.pack('<I', 5)) == b'abc'
assert cmd(0x2c, struct.pack('<I', 5) + bytes(129))[0] == OVERFLOW and good(0x16, b'\0') == b'\0'
# the pool: 128 contexts, how many are in use. No answer means 'full' to coreauthd (kaud150: "exceeded number of allocated contexts")
def pool(): return struct.unpack('<13H', good(0x19, struct.pack('<I', 0x45), room=128))
before = pool(); more = new(); after = pool()
assert before[:2] == (128, 96) and before[2] == before[3] == acm.acm_store_contexts(store) - 1 and not any(before[4:])
assert after[2] == after[3] == before[2] + 1 and cmd(0x02, more)[0] == 0 and pool() == before
assert cmd(0x19, struct.pack('<I', 0x45), room=25)[0] == OVERFLOW and cmd(0x2c, struct.pack('<I', 0x45) + bytes(26))[0] == DENIED
for op in (0, 0x07, 0x1a, 0x2e, 0x32, 0x35, 0x3f, 0x40, 0xff): assert cmd(op, h + bytes(16))[0] == UNSUPPORTED
assert set_data(h, 20, bytes(257)) == OVERFLOW and cmd(0x28, h + struct.pack('<II', 7, 0xffffffff) + b'12')[0] == INVALID
assert cmd(0x28, h + struct.pack('<II', 20, 1) + b'x' + struct.pack('<III', 1, 14, 0xffffffff))[0] == INVALID
import random as rnd
rnd.seed(1)
for _ in range(30000):
    body = bytearray((h if rnd.random() < .8 else b'') + bytes(rnd.choice((0, 1, 2, 7, 12, 14, 255, rnd.randrange(256))) for _ in range(rnd.randrange(60))))
    cmd(rnd.randrange(0x41), bytes(body), rnd.choice((0, 1, 4, 21, 600)))
# contexts: delete, the pool is never full, the oldest unverified one goes first
acm.acm_store_init(store, random)
keep = new(); assert mark(keep) == 0
first = new(); rest = [new() for _ in range(126)]
assert acm.acm_store_contexts(store) == 128 and pool()[2:4] == (128, 128)
good(0x13, first)                                   # used again: no longer the oldest
extra = new()
assert acm.acm_store_contexts(store) == 128 and policy(keep, 'DeviceOwnerAuthentication') and cmd(0x13, first)[0] == 0
assert cmd(0x13, rest[0])[0] == INVALID and cmd(0x13, extra)[0] == 0
assert cmd(0x02, extra)[0] == 0 and cmd(0x02, extra)[0] == 0 and cmd(0x13, extra)[0] == INVALID and acm.acm_store_contexts(store) == 127
random_ok = False; assert cmd(0x24)[0] == NO_MEMORY
row = ctypes.create_string_buffer(400)
n = acm.acm_store_row(store, row, ctypes.c_size_t(400))
assert 0 < n < 400 and keep.hex().encode() not in row.value
for size in (1, 8, 60, 100): acm.acm_store_row(store, ctypes.create_string_buffer(size), ctypes.c_size_t(size))
print(row.value.decode())
print('PASS')
