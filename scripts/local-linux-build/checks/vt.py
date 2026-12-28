import sys,struct,collections
sys.path.insert(0,'dev/unixnu-core/kits/XnuPrelink')
from kc_image import Image
import subprocess
def load(p):
    im=Image(open(p,'rb').read()); by={}; at=collections.defaultdict(list)
    for l in subprocess.run(['llvm-nm','-n',p],capture_output=True,text=True).stdout.splitlines():
        a=l.split()
        if len(a)==3 and len(a[0])==16: by.setdefault(a[2],int(a[0],16)); at[int(a[0],16)].append(a[2])
    return im,by,at,sorted(at)
from bisect import bisect_right
def rd(im,va):
    for s in im.segments:
        if s['va']<=va<s['va']+s['filesize' if 'filesize' in s else 'size']:
            return struct.unpack_from('<Q',im.data,s['fileoff']+va-s['va'])[0]
def table(o,n):
    im,by,at,ks=o; va=by[n]; e=ks[bisect_right(ks,va)]; r=[]
    for q in range(va,min(e,va+0x2000),8):
        v=rd(im,q)
        if v is None: break
        if v==0: r.append(0); continue
        base=im.base; t=(v&0x3fffffff)+base; auth=v>>63
        r.append((tuple(sorted(at.get(t,[hex(t-base)]))),auth,(v>>32)&0xffff if auth else 0,(v>>48)&1 if auth else 0,(v>>49)&3 if auth else 0))
    while r and r[-1]==0: r.pop()
    return r
A,B=load(sys.argv[1]),load(sys.argv[2])
va={n for n in A[1] if n.startswith('__ZTV')}; vb={n for n in B[1] if n.startswith('__ZTV')}
print('symbols',len(A[1]),len(B[1]),'vtables',len(va),len(vb),'only mac',sorted(va-vb)[:10],'only local',sorted(vb-va)[:10])
s=d=0; ex=[]; ent=0; dn=0
for n in sorted(va&vb):
    x,y=table(A,n),table(B,n); bad=len(x)!=len(y)
    for i,(p,q) in enumerate(zip(x,y)):
        ent+=1
        if p==0 or q==0: diff=p!=q; 
        else: diff=p[1:]!=q[1:] or not(set(p[0])&set(q[0]))
        if diff: bad=True; dn+=1; ex.append((n,i,p,q)) if len(ex)<8 else None
    s+=not bad; d+=bad
print('identical tables',s,'different',d,'entries',ent,'different entries',dn)
for e in ex: print('  ',e)
ga={n for n in A[1] if n.startswith('_')}; gb=set(B[1])
print('names only in mac',len(ga-gb),'only local',len(gb-ga))
