"""Bring-up ONLY: let the AppleImage4 `security.mac.img4.ignition_blob` sysctl handler return without waiting.

Handler (original AppleImage4, 0xfffffff008d131fc), after the IOTaskHasEntitlement gate passes, does
    IOLockLock(state[0]); lck_mtx_gate_try_close / lck_mtx_gate_wait(state[0], state[1]) ...; IOLockUnlock;
    while (!(state[+0x10] & 1)) IOSleep(1);               // poll a "blob ready" byte
    sysctl_handle_opaque(oid, oid->arg1, oid->arg2, req)  // copy the 132-byte blob out
The gate is held by the kext's own init path and released by a function (0x8d16ff0, gate steal+open) that has no
caller anywhere in the cache (no bl/b, adrp+add, adr or data pointer in any encoding), so in this boot launchd
blocks in lck_mtx_gate_wait forever (hardware, i123-i125).

This patch replaces the first instruction of that wait section (`add x25,x24,#0x18` at handler+0xa8) with
`b handler+0x130`, the sysctl_handle_opaque copy-out.  It is a synchronisation skip, not a signature or
entitlement bypass (the entitlement check before it stays active).  launchd receives whatever the kext put in the
132-byte blob buffer.

Checks: the displaced word and the destination word are verified against the shipped bytes before patching.
"""
import struct,sys
k=sys.argv[1]
H=0xfffffff008d131fc
SITE=H+0xa8; DEST=H+0x130
d=bytearray(open(k,'rb').read())
n=struct.unpack_from('<I',d,16)[0]; p=32; segs=[]
for _ in range(n):
    cmd,sz=struct.unpack_from('<II',d,p)
    if cmd==0x19:
        va,vs,fo,fs=struct.unpack_from('<QQQQ',d,p+24); segs.append((va,fo,fs))
    p+=sz
def off(va):
    for a,f,fs in segs:
        if a<=va<a+fs: return f+va-a
w=lambda va:struct.unpack_from('<I',d,off(va))[0]
assert w(H)==0xd503245f and w(H+4)==0xd503237f, 'handler prologue (bti c; pacibsp) not found'
assert w(SITE)==0x91006319, 'site is not add x25,x24,#0x18: %#x'%w(SITE)
assert w(DEST)==0xf9400ea1, 'destination is not ldr x1,[x21,#0x18]: %#x'%w(DEST)
imm=(DEST-SITE)>>2
struct.pack_into('<I',d,off(SITE),0x14000000|(imm&0x3ffffff))
open(k,'wb').write(d)
print('ignskip: %#x -> b %#x (skips lock/gate/flag wait in the ignition_blob handler)'%(SITE,DEST))
