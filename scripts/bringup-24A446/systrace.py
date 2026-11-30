"""Bring-up probe: log every BSD syscall (and Mach trap) made by a low pid, to see what launchd does
after the Darwin Ignition banner and where it blocks.

Hooks the first instruction (`pacibsp`) of the native _unix_syscall and _mach_syscall with a branch to
a cave.  The cave saves the argument registers, asks _proc_pid for the caller's pid (proc is x2 for
unix_syscall, _current_proc() for mach_syscall), and for pid <= PIDMAX prints through _IOLog
    SYS  pid <pid> n <syscall number>
    MACH pid <pid> n <trap number, hex, negative for Mach traps>
then restores everything, executes the displaced `pacibsp` and jumps back to function+4.
Variadic IOLog arguments go on the stack (Apple arm64 ABI), as in logstub.py.

Cave: 0xfffffff00ab12600..0xfffffff00ab12840 (zero in the shipped kernel; logstub ends at 0xab12540 and
pmgrprobe starts at 0xab12b00).  Branch labels are resolved by assembling to an object
(llvm-mc -show-encoding leaves fixup placeholder bytes that a regex silently drops).
"""
import os,struct,subprocess,sys,tempfile
CAVE=0xfffffff00ab12600; CAVE_SPAN=0x4e0   # the core caves; HOLD/CDHASH caves use CAVE+0x6c0..CAVE+0x920 (below)
PIDMAX=64
k=sys.argv[1]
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
names={}
for l in subprocess.run(['llvm-nm',k],capture_output=True,text=True).stdout.splitlines():
    t=l.split()
    if len(t)==3 and all(c in '0123456789abcdef' for c in t[0]): names.setdefault(t[2],int(t[0],16))
UNIX,MACH,PID,CUR,PRINTF,COPYIN,IOSLEEP,GATEWAIT=(names[s] for s in ('_unix_syscall','_mach_syscall','_proc_pid','_current_proc','_IOLog','_copyin','_IOSleep','_lck_mtx_gate_wait'))
OWNERCP=names.get('_native_owner_cache_checkpoint'); VOLDEV=names.get('_native_verified_block_volume_device')
w=lambda va:struct.unpack_from('<I',d,off(va))[0]
assert w(UNIX)==0xd503237f and w(MACH)==0xd503237f, 'hook sites do not start with pacibsp'
assert not any(d[off(CAVE):off(CAVE)+CAVE_SPAN]), 'cave not empty'
def encobj(s):
    with tempfile.TemporaryDirectory() as t:
        subprocess.run(['llvm-mc','-triple=aarch64','-mattr=+v8.5a,+pauth','-filetype=obj','-o',t+'/a.o'],input=s,text=True,check=True)
        subprocess.run(['llvm-objcopy','-O','binary','-j','.text',t+'/a.o',t+'/a.bin'],check=True)
        b=open(t+'/a.bin','rb').read()
    assert b and len(b)%4==0
    return list(struct.unpack('<%dI'%(len(b)//4),b))
def b(frm,to,link=False):
    imm=(to-frm)>>2; assert -(1<<25)<=imm<(1<<25)
    return (0x94000000 if link else 0x14000000)|(imm&0x3ffffff)
def adrp(rd,frm,to):
    imm=((to&~0xfff)-(frm&~0xfff))>>12; return 0x90000000|((imm&3)<<29)|(((imm>>2)&0x7ffff)<<5)|rd
def addimm(rd,rn,imm): return 0x91000000|((imm&0xfff)<<10)|(rn<<5)|rd
def cbz0(frm,to): return 0xb4000000|((((to-frm)>>2)&0x7ffff)<<5)   # cbz x0
def bcond(frm,to,cond): return 0x54000000|cond|((((to-frm)>>2)&0x7ffff)<<5)

def gen(base,fmt_va,hook,mach,fmt3_va=None,pf_va=None):
    code=[]
    at=lambda: base+4*len(code)
    fix=[]                                   # indices of conditional branches to patch -> RESTORE
    code+=encobj("sub sp,sp,#0xc0\nstp x29,x30,[sp,#0xb0]\nstp x0,x1,[sp,#0x80]\nstp x2,x3,[sp,#0x90]\n")
    if mach: code.append(b(at(),CUR,True))
    else:    code+=encobj("mov x0,x2\n")
    code.append(b(at(),PID,True))
    code+=encobj("mov w9,w0\ncmp w9,#%d\n"%PIDMAX)
    fix.append((len(code),8)); code.append(0)                       # b.hi RESTORE
    code+=encobj("str x9,[sp,#0x70]\nldr x10,[sp,#0x80]\nldr x10,[x10,#0x88]\nstr x9,[sp]\nstr x10,[sp,#8]\n")
    code.append(adrp(0,at(),fmt_va)); code.append(addimm(0,0,fmt_va&0xfff))
    code.append(b(at(),PRINTF,True))
    if not mach:
        # path-taking syscalls (open, access, readlink, stat/lstat/stat64/lstat64, getattrlist, open_nocancel: path is arg 0;
        # openat, faccessat, fstatat, fstatat64: path is arg 1): copy the path in and print it.
        cmps=''.join('cmp x10,#%d\nb.eq 1f\n'%n for n in (5,33,58,188,190,220,338,340,398))
        cmps+=''.join('cmp x10,#%d\nb.eq 2f\n'%n for n in (463,466,469,470))
        code+=encobj("ldr x9,[sp,#0x80]\nldr x10,[x9,#0x88]\nmov x0,xzr\n"+cmps+"b 3f\n1:\nldr x0,[x9,#8]\nb 3f\n2:\nldr x0,[x9,#0x10]\n3:\n")
        skip=len(code); code.append(0)                                # cbz x0 -> sysctl block (patched below)
        code+=encobj("stp xzr,xzr,[sp,#0x40]\nstp xzr,xzr,[sp,#0x50]\nstp xzr,xzr,[sp,#0x60]\nadd x1,sp,#0x40\nmov x2,#47\n")
        code.append(b(at(),COPYIN,True))
        code+=encobj("ldr x9,[sp,#0x70]\nldr x10,[sp,#0x80]\nldr x10,[x10,#0x88]\nadd x11,sp,#0x40\nstr x9,[sp]\nstp x10,x11,[sp,#8]\n")
        code.append(adrp(0,at(),pf_va)); code.append(addimm(0,0,pf_va&0xfff))
        code.append(b(at(),PRINTF,True))
        code[skip]=cbz0(base+4*skip,base+4*len(code))
        # syscall 202 (sysctl): copy in the MIB and the newp string and print them
        code+=encobj("ldr x9,[sp,#0x80]\nldr x10,[x9,#0x88]\ncmp x10,#202\n")
        fix.append((len(code),1)); code.append(0)                   # b.ne RESTORE
        code+=encobj("stp xzr,xzr,[sp,#0x30]\nstp xzr,xzr,[sp,#0x40]\nstp xzr,xzr,[sp,#0x50]\nstp xzr,xzr,[sp,#0x60]\n"
                     "ldr x0,[x9,#8]\nadd x1,sp,#0x30\nmov x2,#12\n")
        code.append(b(at(),COPYIN,True))
        code+=encobj("ldr x9,[sp,#0x80]\nldr x0,[x9,#0x28]\nadd x1,sp,#0x40\nmov x2,#47\n")
        code.append(b(at(),COPYIN,True))
        code+=encobj("ldr x9,[sp,#0x70]\nldr w10,[sp,#0x30]\nldr w11,[sp,#0x34]\nldr w12,[sp,#0x38]\nadd x13,sp,#0x40\n"
                     "str x9,[sp]\nstp x10,x11,[sp,#8]\nstp x12,x13,[sp,#0x18]\n")
        code.append(adrp(0,at(),fmt3_va)); code.append(addimm(0,0,fmt3_va&0xfff))
        code.append(b(at(),PRINTF,True))
    restore=len(code)
    for idx,cond in fix: code[idx]=bcond(base+4*idx,base+4*restore,cond)
    code+=encobj("ldp x0,x1,[sp,#0x80]\nldp x2,x3,[sp,#0x90]\nldp x29,x30,[sp,#0xb0]\nadd sp,sp,#0xc0\npacibsp\n")
    code.append(b(at(),hook+4))
    return code
UC,MC=CAVE,CAVE+0x1c0; UF,MF,SF,PF=CAVE+0x3a0,CAVE+0x3c0,CAVE+0x3e0,CAVE+0x420
for base,fmt_va,hook,mach,room in ((UC,UF,UNIX,False,0x1c0),(MC,MF,MACH,True,0x60)):
    code=gen(base,fmt_va,hook,mach,SF,PF)
    assert 4*len(code)<=room, 'cave code too long: %d bytes (room %d)'%(4*len(code),room)
    for i,x in enumerate(code): struct.pack_into('<I',d,off(base)+4*i,x)
    struct.pack_into('<I',d,off(hook),b(hook,base))
fu=b'SYS pid %lld n %lld\n\0'; fm=b'MACH pid %lld n %llx\n\0'; fs=b'SYSCTL pid %lld mib %x %x %x name %s\n\0'; fp=b'PATH pid %lld n %lld %s\n\0'
assert len(fu)<=0x20 and len(fm)<=0x20 and len(fs)<=0x40 and len(fp)<=0x40
d[off(UF):off(UF)+len(fu)]=fu; d[off(MF):off(MF)+len(fm)]=fm; d[off(SF):off(SF)+len(fs)]=fs; d[off(PF):off(PF)+len(fp)]=fp

# Function-entry tracers: hook the SECOND instruction (the first is a BTI/PACIBSP landing pad that indirect
# calls through GOT stubs require), print the first two argument registers, run the displaced instruction.
def gen_fn(base,fmt_va,hook,mode='ints',site=4):
    code=[]; at=lambda: base+4*len(code)
    disp=w(hook+site)
    assert (disp&0x1f000000) not in (0x10000000,0x14000000,0x34000000,0x54000000,0x90000000) and (disp>>26) not in (5,0x25), 'displaced insn is PC-relative'
    # save/restore ALL argument registers x0-x7: lck_mtx_gate_wait takes a deadline in x4, and an earlier
    # version that restored only x0-x3 made the deadline garbage, the wait time out and the handler panic.
    code+=encobj("sub sp,sp,#0x90\nstp x29,x30,[sp,#0x80]\nstp x0,x1,[sp,#0x30]\nstp x2,x3,[sp,#0x40]\n"
                 "stp x4,x5,[sp,#0x50]\nstp x6,x7,[sp,#0x60]\n"+{'ints':"mov w9,w0\nmov w10,w1\nstp x9,x10,[sp]\n",'str':"str x0,[sp]\n",'cdhash':"ldr x9,[x0,#0x58]\nldr x10,[x0,#0x60]\nstp x9,x10,[sp]\n"}[mode])
    code.append(adrp(0,at(),fmt_va)); code.append(addimm(0,0,fmt_va&0xfff))
    code.append(b(at(),PRINTF,True))
    code+=encobj("ldp x0,x1,[sp,#0x30]\nldp x2,x3,[sp,#0x40]\nldp x4,x5,[sp,#0x50]\nldp x6,x7,[sp,#0x60]\nldp x29,x30,[sp,#0x80]\nadd sp,sp,#0x90\n")
    code.append(disp); code.append(b(at(),hook+site+4))
    return code
FNS=[(GATEWAIT,CAVE+0x280,CAVE+0x480,b'GATEWAIT %llx %llx\n\0','ints')]
if os.environ.get('TRACE_IOSLEEP'): FNS.append((IOSLEEP,CAVE+0x220,CAVE+0x460,b'IOSLEEP %lld\n\0','ints'))   # floods the log
if OWNERCP: FNS.append((OWNERCP,CAVE+0x2e0,CAVE+0x4a0,b'OWNERCP status %lld auth %lld\n\0','ints'))
if VOLDEV: FNS.append((VOLDEV,CAVE+0x340,CAVE+0x4c0,b'VOLDEV %s\n\0','str'))

CDW=names.get('_csblob_get_cdhash_with_length'); CDH=names.get('_csblob_get_cdhash')
if os.environ.get('TRACE_CDHASH'):
    if CDW: FNS.append((CDW,CAVE+0x780,CAVE+0x860,b'CDHASH %llx %llx\n\0','cdhash',8))     # +4 is a PC-relative cbz, hook +8
    if CDH: FNS.append((CDH,CAVE+0x7e0,CAVE+0x880,b'CDHASH %llx %llx\n\0','cdhash',4))
for hook,base,fmt_va,fmt,mode,*rest in FNS:
    site=rest[0] if rest else 4
    code=gen_fn(base,fmt_va,hook,mode,site)
    assert 4*len(code)<=0x60, 'fn cave too long: %d'%(4*len(code))
    assert not any(d[off(base):off(base)+0x60]) and not any(d[off(fmt_va):off(fmt_va)+0x20]), 'fn cave not empty'
    for i,x in enumerate(code): struct.pack_into('<I',d,off(base)+4*i,x)
    d[off(fmt_va):off(fmt_va)+len(fmt)]=fmt
    struct.pack_into('<I',d,off(hook+site),b(hook+site,base))

# HOLD: spin in sync() (called by the initproc-exit path right before the panic) after printing the owner mount state and
# the trust cache module counts, so the log stays on screen instead of being covered by the panic overlay.
if os.environ.get('HOLD_SYNC'):
    SYNC=names['_sync']; HB=CAVE+0x6c0; HF=CAVE+0x8a0     # cave CAVE+0x6c0..0x780, fmt CAVE+0x8a0..0x920
    var=['_native_owner_cache_stage','_native_owner_cache_status','_native_owner_cache_authorized','_native_owner_cache_native_union',
         '_num_static_trust_caches','_num_engineering_trust_caches','_num_loadable_trust_caches']
    hcode=[]; hat=lambda: HB+4*len(hcode)
    hcode+=encobj("sub sp,sp,#0x60\nstp x29,x30,[sp,#0x50]\n")
    for i,v in enumerate(var):
        a=names.get(v)
        if a is None: hcode+=encobj("str xzr,[sp,#%d]\n"%(8*i)); continue
        hcode.append(adrp(9,hat(),a)); hcode.append(0xb9800000|(((a&0xfff)>>2)<<10)|(9<<5)|10)     # ldrsw x10,[x9,#lo12]
        hcode+=encobj("str x10,[sp,#%d]\n"%(8*i))
    hcode.append(adrp(0,hat(),HF)); hcode.append(addimm(0,0,HF&0xfff)); hcode.append(b(hat(),PRINTF,True))
    hcode.append(0x14000000)                                                                         # b .
    assert 4*len(hcode)<=0xc0, 'hold cave too long: %d'%(4*len(hcode))
    assert not any(d[off(HB):off(HB)+0xc0]) and not any(d[off(HF):off(HF)+0x80]), 'hold cave not empty'
    for i,x in enumerate(hcode): struct.pack_into('<I',d,off(HB)+4*i,x)
    hf=b'HOLD owner stage %lld status %lld auth %lld union %lld | tc static %lld eng %lld loadable %lld\n\0'
    assert len(hf)<=0x80; d[off(HF):off(HF)+len(hf)]=hf
    assert w(SYNC+4)==0xa9bf7bfd, 'unexpected sync second instruction'
    struct.pack_into('<I',d,off(SYNC+4),b(SYNC+4,HB))
open(k,'wb').write(d)
print('systrace: unix_syscall %#x -> %#x, mach_syscall %#x -> %#x, pid<=%d'%(UNIX,UC,MACH,MC,PIDMAX))
