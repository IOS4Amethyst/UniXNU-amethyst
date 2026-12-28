import sys,array,collections,pickle
f,OUT=sys.argv[1:3]; sys.argv=['x',f]; sys.path.insert(0,__import__('os').path.dirname(__import__('os').path.abspath(__file__))); import sym
N={0xdac10000:'pacia',0xdac10800:'pacda',0xdac11000:'autia',0xdac11800:'autda'}
s=max((s for s in sym.segs if 0xfffffff00ab00000<=s[0]<0xfffffff00b400000),key=lambda s:s[3]); w=array.array('I',sym.b[s[2]:s[2]+s[3]]); D={}; p={}
starts={(a-s[0])//4 for a,n in sym.S if s[0]<=a<s[0]+s[3]}
for i,x in enumerate(w):
    if i in starts: p={}
    d=x&31
    if x&0xffe00000==0xd2800000: p[d]=x>>5&0xffff
    elif x&0xffe00000==0xf2e00000: p[d]=('b',x>>5&0xffff)
    elif x&0xffe0ffe0==0xaa0003e0: p[d]=p.get(x>>16&31,'reg')
    elif x&0xfffffc00 in N:
        r=x>>5&31; D.setdefault((N[x&0xfffffc00],p.get(r,'reg')),[]).append(s[0]+4*i)
    elif x&0xfffffc00 in(0xd73f0800,0xd71f0800): D.setdefault(('call',p.get(d,'reg')),[]).append(s[0]+4*i)
    elif x>>26 not in(5,0x25) and x&0x7c000000!=0x34000000 and x&0xff000000!=0x54000000 and x>>24 not in(0xf9,0xb9,0x39,0xa9) : p.pop(d,None)
R={k:[sym.name(v).rsplit('+',1)[0] for v in L] for k,L in D.items()}
pickle.dump((R,{n for _,n in sym.S}),open(OUT,'wb'))
