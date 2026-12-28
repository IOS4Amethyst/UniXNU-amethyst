import sys,os,struct,subprocess,importlib.util
s=importlib.util.spec_from_file_location('l',os.environ['AMETHYST_BOARD']+'/scripts/bringup-24A446/check-darwinboot-load.py'); l=importlib.util.module_from_spec(s); s.loader.exec_module(l)
b=open(sys.argv[1],'rb').read(); a=l.kernel_header(b); o=a+32; S=[];segs=[]
for _ in range(struct.unpack_from('<I',b,a+16)[0]):
    c,z=struct.unpack_from('<II',b,o)
    if c==0x19: segs.append(struct.unpack_from('<4Q',b,o+24))
    if c==2:
        so,n,st,_=struct.unpack_from('<4I',b,o+8)
        for k in range(n):
            x,t,_,_,v=struct.unpack_from('<IBBHQ',b,so+16*k)
            if not t&0xe0 and t&0xe==0xe: S.append((v,b[st+x:b.index(b'\0',st+x)].decode()))
    o+=z
S.sort(); import bisect
def name(v):
    i=bisect.bisect(S,(v,'\xff'))-1; return '%s+%#x'%(S[i][1],v-S[i][0]) if i>=0 else hex(v)
def rd(v,n):
    for va,vs,fo,fs in segs:
        if va<=v<va+fs: return b[fo+v-va:fo+v-va+n]
def dis(v,n):
    r=rd(v,4*n); t='\n'.join(' '.join('0x%02x'%c for c in r[j:j+4]) for j in range(0,len(r),4))
    L=[x.strip().replace('\t',' ') for x in subprocess.run(['llvm-mc','--disassemble','-triple=arm64e-apple-ios','-mattr=+all'],input=t,capture_output=True,text=True).stdout.splitlines() if x.strip() and not x.strip().startswith('.')]
    for i,x in enumerate(L):
        w=struct.unpack_from('<I',r,4*i)[0]; e=''
        if w>>26 in(5,0x25): d=w&0x3ffffff; d-=(d>>25)<<26; e=' ; '+name(v+4*i+4*d)
        print(hex(v+4*i),x,e)
if __name__=='__main__':
    for q in sys.argv[2:]:
        q=int(q,16); print('=====',hex(q),name(q)); dis(q-0x60,34)
