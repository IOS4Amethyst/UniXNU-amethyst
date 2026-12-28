"""Calls whose pointer was signed as a constant a few instructions earlier with another discriminator. Linear scan of __TEXT_EXEC of the xnu member."""
import sys,struct,array; f=sys.argv[1]; sys.argv=['x',f]; sys.path.insert(0,__import__('os').path.dirname(__import__('os').path.abspath(__file__))); import sym
seg=max((s for s in sym.segs if s[0]>=0xfffffff00ab00000 and s[0]<0xfffffff00b400000),key=lambda s:s[3]); va=seg[0]; w=array.array('I',sym.b[seg[2]:seg[2]+seg[3]]); bad=[]; ok=0
imm={}; sig={}
for i,x in enumerate(w):
    d=x&31
    if x&0xffe00000==0xd2800000: imm[d]=x>>5&0xffff; sig.pop(d,None); continue
    if x&0xffe00000 in(0xf2a00000,0xf2c00000,0xf2e00000): imm.pop(d,None); continue
    if x&0xfffffc00 in(0xdac10000,): # pacia rd,rn
        n=x>>5&31; sig[d]=imm.get(n,('reg',n)); continue
    if x&0xffffffe0==0xdac123e0: sig[d]=0; continue
    if x&0xffe0ffe0==0xaa0003e0:
        s=x>>16&31
        if s in sig: sig[d]=sig[s]
        else: sig.pop(d,None)
        if s in imm: imm[d]=imm[s]
        else: imm.pop(d,None)
        continue
    br = x&0xfffff800; r=x>>5&31
    if x&0xfffffc00==0xd73f0800 or x&0xfffffc00==0xd71f0800:
        m=x&31
        if r in sig:
            if sig[r]==imm.get(m): ok+=1
            else: bad.append((va+4*i,sig[r],imm.get(m)))
        imm.clear(); sig.clear(); continue
    if x&0xfffffc1f==0xd63f081f or x&0xfffffc1f==0xd61f081f:
        if r in sig: (bad.append((va+4*i,sig[r],0)) if sig[r]!=0 else None); ok+=sig[r]==0
        imm.clear(); sig.clear(); continue
    if x>>26==0x25 or x>>26==5 or x&0xfffffc1f==0xd65f0000&0xfffffc1f or x==0xd65f0fff: imm.clear(); sig.clear(); continue
    if d in sig and (x>>25&0xf) in(8,9,10,13,5) and not x&0x3b000000==0x39000000: sig.pop(d,None)
print(f,'signed-constant calls ok',ok,'mismatched',len(bad))
from collections import Counter
print(Counter(sym.name(v).rsplit('+',1)[0] for v,_,_ in bad).most_common(40))
for v,a,b in bad[:12]: print(hex(v),sym.name(v),a if isinstance(a,tuple) else hex(a),b if b is None else hex(b))
