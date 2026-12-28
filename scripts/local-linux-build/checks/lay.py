import sys; exec(open(__import__('os').path.join(__import__('os').path.dirname(__import__('os').path.abspath(__file__)),'vt.py')).read().split("va={n for")[0])
import collections
def cs(im,v):
    t=(v&0x3fffffff)+im.base
    for s in im.segments:
        if s['va']<=t<s['va']+s['size']:
            o=s['fileoff']+t-s['va']; return bytes(im.data[o:im.data.index(b'\0',o)]).decode('latin1')
def secs(im):
    n=struct.unpack_from('<I',im.data,16)[0]; p=32
    for _ in range(n):
        c,z=struct.unpack_from('<II',im.data,p)
        if c==0x19:
            k=struct.unpack_from('<I',im.data,p+64)[0]
            for i in range(k):
                q=p+72+80*i; sn=im.data[q:q+16].split(b'\0')[0].decode(); sg=im.data[q+16:q+32].split(b'\0')[0].decode(); va,sz,fo=struct.unpack_from('<QQI',im.data,q+32); yield sg,sn,va,sz,fo
        p+=z
def views(o):
    im=o[0]; r=collections.defaultdict(set)
    for sg,sn,va,sz,fo in secs(im):
        if sn=='__kalloc_type':
            for a in range(0,sz-63,64):
                z,st,nm,nx,sig,fl,size=struct.unpack_from('<5Q2I',im.data,fo+a)
                if nm: r[cs(im,nm)].add((cs(im,sig) if sig else None,size))
    return r
v,w=views(A),views(B); both=set(v)&set(w); d=[k for k in both if v[k]!=w[k]]
print('kalloc types mac',len(v),'local',len(w),'shared',len(both),'same',len(both)-len(d),'different',len(d)); [print('   ',k,sorted(v[k],key=str),sorted(w[k],key=str)) for k in sorted(d)[:12]]
print('  only mac',sorted(set(v)-set(w))[:12]); print('  only local',sorted(set(w)-set(v))[:12])
def auths(o):
    im,by,at,ks=o; r=collections.defaultdict(collections.Counter)
    for sg,sn,va,sz,fo in secs(im):
        if sg.startswith('__DATA') and fo and sn not in('__bss','__common'):
            for a in range(0,sz-7,8):
                x=struct.unpack_from('<Q',im.data,fo+a)[0]
                if x>>63:
                    t=(x&0x3fffffff)+im.base
                    for n in at.get(t,()): r[n][((x>>32)&0xffff,(x>>48)&1,(x>>49)&3)]+=1
    return r
p,q=auths(A),auths(B); s=set(p)&set(q); bad=[n for n in s if set(p[n])!=set(q[n]) and n.startswith('_') and len(A[1])]
print('signed-pointer targets mac',len(p),'local',len(q),'shared',len(s),'signing sets differ',len(bad))
for n in sorted(bad)[:14]: print('   ',n,dict(p[n]),dict(q[n]))
