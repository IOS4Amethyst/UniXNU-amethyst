# which map keys the emitter really uses, and whether those agree with the Mac build by name
import sys,json,collections,subprocess
sys.path.insert(0,'dev/unixnu-core/kits/XnuPrelink')
import fileset_segmented as S, fileset_emit as F
L=sys.argv[1]; C=sys.argv[2]; N='tree/build/xnu/ios-obj/RELEASE_ARM64_BCM2837/mach.release.bcm2837.unstripped.noctf'; M='dev/unixnu-core/out/amethyst/ios-27.0.1-24A446-d94ap/ios27_data_16k/'
used=set()
class D(dict):
    def get(self,k,d=None):
        if k in self: used.add(k)
        return dict.get(self,k,d)
    def __getitem__(self,k): used.add(k); return dict.__getitem__(self,k)
class E(S.SegmentedEmit):
    def __init__(self,c,n,p,*a,**k): super().__init__(c,n,D(p),*a,**k)
S.SegmentedEmit=E
rep=json.load(open(L+'/kernel.json')); m=json.load(open(L+'/kernel.map.json')); c=json.load(open(C+'/kernel/kernel.map.json'))
cmd=open(__import__('os').environ['BUILDLOG']).read().split('emit_prelink.py --kernel')[1].split('\n')[0].split(); roots=[cmd[i+1] for i,a in enumerate(cmd) if a=='--root']
img,r=F.emit_images(open('../amethyst-d94ap-stage/core/out/ipsw/24A446/kernelcache.decompressed','rb').read(),open(M+N,'rb').read(),m,roots,None,{'com.apple.driver.AppleMobileFileIntegrity':0xfffffff00921000c},16384)
print('reproduced',r['candidate_sha256']==rep['candidate_sha256'],'missing',len(r['missing']))
def syms(p):
    d=collections.defaultdict(set)
    for l in subprocess.run(['llvm-nm','-a',p],capture_output=True,text=True).stdout.splitlines():
        a=l.split()
        if len(a)>=3 and len(a[0])==16: d[int(a[0],16)].add(a[2])
    return d
sc,sl=syms(C+'/'+N),syms(M+N); slide=int(rep['collection_slide'],16)
A={**c['functions'],**c['data']}; B={**m['functions'],**m['data']}; res=collections.Counter()
for k in sorted(used):
    k=hex(k-slide); a,b=A.get(k),B.get(k)
    if not a: res['not in mac map']+=1; print('  notmac',k,b); continue
    if not b: res['site only']+=1; continue
    x,y=int(a['native'],16),int(b['native'],16)
    ok=bool((sc[x]|{a['name']})&(sl[y]|{b['name']})) and a.get('addend',0)==b.get('addend',0)
    res['same' if ok else 'DIFFERENT']+=1
    if not ok: print('  diff',k,a,b,sorted(sc[x])[:3],sorted(sl[y])[:3])
print('used targets',len(used),dict(res))
