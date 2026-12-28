# fn.py OUT FILE : per-function references (callees, strings, data symbols)
import struct,sys,re,bisect,collections,pickle,array
def load(p):
    b=open(p,'rb').read(); n=struct.unpack_from('<I',b,16)[0]; o=32; S=[];Y=[]
    for _ in range(n):
        c,z=struct.unpack_from('<II',b,o)
        if c==0x19:
            for i in range(struct.unpack_from('<I',b,o+64)[0]):
                q=o+72+80*i; va,sz,fo,al,_,_,fl=struct.unpack_from('<QQIIIII',b,q+32)
                S.append((b[q+16:q+32].rstrip(b'\0').decode(),b[q:q+16].rstrip(b'\0').decode(),va,sz,fo,al,fl))
        if c==2:
            so,k,st,_=struct.unpack_from('<4I',b,o+8)
            for i in range(k):
                x,t,se,d,v=struct.unpack_from('<IBBHQ',b,so+16*i)
                if not t&0xe0 and t&0xe==0xe: Y.append((v,b[st+x:b.index(b'\0',st+x)].decode('latin1'),t&1,se))
        o+=z
    Y.sort(); return b,S,Y
norm=lambda n:re.sub(r'\.llvm\.\d+','',re.sub(r'\.\d+$','',n))
class K:
    def __init__(s,p):
        s.b,s.S,s.Y=load(p); s.V=[y[0] for y in s.Y]; s.at=collections.defaultdict(list)
        for v,n,e,se in s.Y: s.at[v].append(n)
        s.base=min(x[2] for x in s.S)&~0xfffff
        s.base=[x for x in s.S if x[0]=='__TEXT'][0][2]&~0x3fff
        s.keys=sorted(s.at)
    def sec(s,v):
        for x in s.S:
            if x[2]<=v<x[2]+x[3]: return x
    def name(s,v):
        x=s.sec(v)
        if x and 'cstring' in x[1] or x and x[1]=='__os_log':
            o=x[4]+v-x[2]; return repr(s.b[o:s.b.index(b'\0',o)][:120])
        i=bisect.bisect_right(s.keys,v)-1
        if i<0: return '?'
        ns=sorted(norm(n) for n in s.at[s.keys[i]]); return '|'.join(ns)+('+%x'%(v-s.keys[i]) if v!=s.keys[i] else '')
from collections import defaultdict
out,p=sys.argv[1:3]; k=K(p); R=defaultdict(set); alias={}
sx=[s for s in k.S if s[1] in('__text','__hib_text')]
def istext(v): return any(s[2]<=v<s[2]+s[3] for s in sx)
prim={v:sorted(norm(n) for n in ns)[0] for v,ns in k.at.items()}
cnt=collections.Counter(prim.values()); prim={v:(n if cnt[n]==1 else '%s@%x'%(n,v)) for v,n in prim.items()}
for v,ns in k.at.items():
    for n in ns: alias[norm(n)]=prim[v]
def ref(v):
    s=k.sec(v)
    if not s: return None
    if istext(v): return ('f',prim[v]) if v in prim else None
    if s[1] in('__cstring','__os_log'):
        o=s[4]+v-s[2]
        return ('s',k.b[o:k.b.index(b'\0',o)]) if k.b[o-1]==0 else None
    i=bisect.bisect_right(k.keys,v)-1
    if i<0 or k.sec(k.keys[i])!=s: return None
    n=prim[k.keys[i]]
    return ('d',n)
for s in sx:
    w=array.array('I',k.b[s[4]:s[4]+s[3]//4*4]); va=s[2]; j=bisect.bisect_right(k.keys,va)-1; cur=prim[k.keys[j]] if j>=0 else '?'; pg={}
    for i,x in enumerate(w):
        v=va+4*i
        while j+1<len(k.keys) and k.keys[j+1]<=v: j+=1; cur=prim[k.keys[j]]; pg={}
        if x>>26 in(5,0x25):
            d=x&0x3ffffff; d-=(d>>25)<<26; t=v+4*d
            if t in prim and prim[t]!=cur: R[cur].add(('f',prim[t]))
            if x>>31:
                for q in range(19): pg.pop(q,None)
        elif x&0xfffff800==0xd73f0800 or x&0xfffffc00==0xd63f0800 or x&0xfffffc1f==0xd63f0000:
            for q in range(19): pg.pop(q,None)
        elif x&0x9f000000==0x90000000:
            im=((x>>5&0x7ffff)<<2|x>>29&3); im-=(im>>20)<<21; pg[x&31]=(v&~0xfff)+(im<<12)
        elif x&0x9f000000==0x10000000:
            im=((x>>5&0x7ffff)<<2|x>>29&3); im-=(im>>20)<<21; r=ref(v+im); r and R[cur].add(r)
        elif x&0xff800000==0x91000000 and (x>>5&31) in pg:
            t=pg[x>>5&31]+((x>>10&0xfff)<<(12 if x>>22&1 else 0)); r=ref(t); r and R[cur].add(r)
            pg.pop(x&31,None)
        elif x&0x3b000000==0x39000000 and (x>>5&31) in pg:
            sz=x>>30; 
            if x>>26&1 and x>>23&1: sz=4
            r=ref(pg[x>>5&31]+((x>>10&0xfff)<<sz)); r and R[cur].add(r)
            if not x>>26&1 and x>>22&3: pg.pop(x&31,None)
        elif (x>>25&0xf) in(4,6,12,14):
            if x>>22&1 and not x>>26&1:
                pg.pop(x&31,None)
                if x&0x3a000000==0x28000000: pg.pop(x>>10&31,None)
        elif (x>>25&0xf) in(8,9,5,13): pg.pop(x&31,None)
pickle.dump((dict(R),alias,set(prim.values()),{y[1] for y in k.Y if y[2]}),open(out,'wb')); print(p,len(R),sum(map(len,R.values())))
