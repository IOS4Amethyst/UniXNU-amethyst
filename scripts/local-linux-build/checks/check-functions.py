"""usage: check-functions.py MAC_NOCTF PC_NOCTF [--accept]
Per function: does the PC kernel still call the same functions and use the same strings as the Mac one, allowing for different inlining?
Differences already reviewed are in functions-reviewed.json; any new one fails. --accept rewrites that file: only after reading every line."""
import pickle,sys,re,os,json,subprocess,tempfile
from collections import Counter
from multiprocessing import get_context
H=os.path.dirname(os.path.abspath(__file__)); T=tempfile.TemporaryDirectory()
P=[subprocess.Popen([sys.executable,'-P',H+'/fnrefs.py',T.name+'/%d'%i,f]) for i,f in enumerate(sys.argv[1:3])]
if any(p.wait() for p in P): sys.exit('FAIL: could not read a kernel')
RA,aA,nA,gA=pickle.load(open(T.name+'/0','rb')); RB,aB,nB,gB=pickle.load(open(T.name+'/1','rb'))
isx=lambda n:'OUTLINED_FUNCTION' in n or '.cold' in n
ig=re.compile(r'MergedGlobals|OUTLINED|___stack_chk|_memcpy|_memmove|_memset|_bzero|_strl?cpy|_strncpy|switch\.table|^l_|auth_ptr|_current_percpu_base|_panic|kernelVersion|_version|UUID_NULL|^/|\.c$|\.h$|\.cpp$')
def cl(R):
    o={}
    for f,s in R.items():
        o[f]={(t,x.decode('latin1') if t=='s' else x) for t,x in s}
        o[f]={q for q in o[f] if not ig.search(q[1]) or isx(q[1])}
    return o
RA,RB=cl(RA),cl(RB)
B=lambda q:(q[0],q[1].split('@')[0]) if q[0]!='s' else q
def go(F):
    a,b=set(RA.get(F,())),set(RB.get(F,())); da=set();db=set();la=set();lb=set()
    for _ in range(12):
        ch=False; ba={B(q) for q in a}; bb={B(q) for q in b}
        for S,O,R,d in((a,bb,RA,da),(b,ba,RB,db)):
            for q in [q for q in S if q[0]=='f' and (B(q) not in O or isx(q[1])) and q[1] not in d]:
                n=q[1]; r=R.get(n,set())
                if not r and not isx(n): (la if S is a else lb).add(n.split('@')[0])
                if isx(n) or not r or sum(B(z) in O for z in r)*2>=len(r): d.add(n); S.discard(q); S|={z for z in r if z[1] not in d and z[1]!=F}; ch=True
        if not ch: break
    a={B(q) for q in a}; b={B(q) for q in b}; x=a-b; y=b-a
    return F,x,y,la-lb,lb-la
if __name__=='__main__':
    L=[F for F in sorted((set(RA)|set(RB))&nA&nB) if not isx(F) and '@' not in F]
    with get_context('fork').Pool(10) as p: r=p.map(go,L,200)
    now=sorted({'%s %s %s'%(side,F,str(q[1])[:90]) for F,x,y,a,b in r for side,S in(('mac',[q for q in x if q[0]!='d']+[('f',n) for n in a]),('pc',[q for q in y if q[0]!='d']+[('f',n) for n in b])) for q in S if not str(q[1]).startswith('lJTI')})
    J=H+'/functions-reviewed.json'
    if '--accept' in sys.argv: json.dump(now,open(J,'w'),indent=0); print('accepted',len(now)); sys.exit()
    old=set(json.load(open(J))); new=[n for n in now if n not in old]
    print('functions',len(L),'reviewed differences',len(now)-len(new),'new',len(new))
    for n in new[:25]: print('  only',n)
    print('FAIL' if new else 'PASS'); sys.exit(bool(new))
