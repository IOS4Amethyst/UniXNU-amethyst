"""adhoc-sign.py IN OUT IDENTIFIER [ENTITLEMENTS.plist] : sign a thin 64-bit main executable or library ad hoc, as codesign --sign - --pagesize 4096 does
(CodeDirectory 0x20400 with SHA-256, empty requirements, XML and DER entitlements, empty CMS). --check SIGNED re-signs a codesign-signed file and compares.
adhoc-sign.py --resign IN OUT : IN is an ad hoc signed file whose contents were changed in place. Only the page hashes of its CodeDirectory are made
new; identifier, flags, entitlements (XML and DER), requirements and every other byte of the signature stay as they were."""
import hashlib,plistlib,struct,sys
B4=lambda *a:struct.pack('>%dI'%len(a),*a); H=lambda b:hashlib.sha256(b).digest(); blob=lambda m,d:B4(m,len(d)+8)+d
def der(t,d): return bytes([t])+(bytes([len(d)]) if len(d)<128 else bytes([0x81,len(d)]) if len(d)<256 else b'\x82'+struct.pack('>H',len(d)))+d
def dv(v):
    if isinstance(v,bool): return der(1,b'\xff' if v else b'\0')
    if isinstance(v,str): return der(12,v.encode())
    if isinstance(v,int): return der(2,v.to_bytes(v.bit_length()//8+1,'big',signed=True))
    if isinstance(v,list): return der(0x30,b''.join(map(dv,v)))
    if isinstance(v,dict): return der(0xb0,b''.join(der(0x30,der(12,k.encode())+dv(x)) for k,x in sorted(v.items(),key=lambda i:i[0].encode())))
    raise ValueError(type(v))
def cmds(b):
    assert b[:4]==b'\xcf\xfa\xed\xfe'; o=32
    for _ in range(struct.unpack_from('<I',b,16)[0]):
        c,s=struct.unpack_from('<II',b,o); yield c,s,o; o+=s
def sign(raw,ident,ent):
    b=bytearray(raw); assert not any(c==0x1d for c,_,_ in cmds(b)),'already signed'
    seg={bytes(b[o+8:o+24]).rstrip(b'\0').decode():(o,)+struct.unpack_from('<QQQQ',b,o+24) for c,s,o in cmds(b) if c==0x19}
    lo,lva,lvs,lfo,lfs=seg['__LINKEDIT']; assert lfo+lfs==len(b); b+=b'\0'*(-len(b)%16); limit=len(b)
    n,sz=struct.unpack_from('<II',b,16); first=min(struct.unpack_from('<I',b,o+72+80*i+48)[0] for c,s,o in cmds(b) if c==0x19 for i in range(struct.unpack_from('<I',b,o+64)[0]) if struct.unpack_from('<I',b,o+72+80*i+48)[0])
    assert 32+sz+16<=first and not any(b[32+sz:32+sz+16]); 
    req=blob(0xfade0c01,B4(0)); parts={2:req}
    if ent is not None: parts[5]=blob(0xfade7171,ent); parts[7]=blob(0xfade7172,dv_top(plistlib.loads(ent)))
    slots=max(parts); pages=(limit+4095)//4096; idb=ident.encode()+b'\0'; ho=88+len(idb)+32*slots; cdlen=ho+32*pages
    total=12+8*(len(parts)+2)+cdlen+sum(map(len,parts.values()))+8; room=(total+15)&~15
    return b,limit,parts,slots,pages,idb,ho,cdlen,seg,lo,lfo,n,sz,total
def dv_top(d): return der(0x70,der(2,b'\1')+dv(d))
def build(raw,ident,ent,datasize=None):
    b,limit,parts,slots,pages,idb,ho,cdlen,seg,lo,lfo,n,sz,total=sign(raw,ident,ent)
    size=datasize or (total+0x4000-1)//16*16
    struct.pack_into('<IIII',b,32+sz,0x1d,16,limit,size); struct.pack_into('<II',b,16,n+1,sz+16)
    fs=limit+size-lfo; struct.pack_into('<QQQ',b,lo+32,(fs+0x3fff)&~0x3fff,lfo,fs)
    t=seg['__TEXT']; cd=B4(0xfade0c02,cdlen,0x20400,2,ho,88,slots,pages,limit)+bytes([32,2,0,12])+B4(0,0,0,0)+struct.pack('>QQQQ',0,t[3],t[4],int(struct.unpack_from('<I',b,12)[0]==2))
    assert len(cd)==88
    cd+=idb+b''.join(H(parts[i]) if i in parts else bytes(32) for i in range(slots,0,-1))+b''.join(H(bytes(b[i:min(i+4096,limit)])) for i in range(0,limit,4096)); assert len(cd)==cdlen
    items=[(0,cd)]+sorted(parts.items())+[(0x10000,blob(0xfade0b01,b''))]; at=12+8*len(items); idx=b'';body=b''
    for k,v in items: idx+=B4(k,at+len(body)); body+=v
    sb=B4(0xfade0cc0,at+len(body),len(items))+idx+body; assert len(sb)==total<=size
    return bytes(b)+sb.ljust(size,b'\0'),H(cd)[:20].hex()
def strip(s):
    b=bytearray(s); (o,)=[o for c,_,o in cmds(b) if c==0x1d]; off,size=struct.unpack_from('<II',b,o+8); n,sz=struct.unpack_from('<II',b,16); assert o+16==32+sz
    b[o:o+16]=bytes(16); struct.pack_into('<II',b,16,n-1,sz-16); lo=next(o for c,_,o in cmds(b) if c==0x19 and b[o+8:o+18]==b'__LINKEDIT'); lfo=struct.unpack_from('<Q',b,lo+40)[0]
    struct.pack_into('<QQQ',b,lo+32,(off-lfo+0x3fff)&~0x3fff,lfo,off-lfo); return bytes(b[:off]),bytes(b[off:off+size]),size
def resign(raw):
    b=bytearray(raw); (o,)=[o for c,_,o in cmds(b) if c==0x1d]; off,size=struct.unpack_from('<II',b,o+8); assert off+size==len(b)
    magic,_,count=struct.unpack_from('>III',b,off); assert magic==0xfade0cc0
    ix=[struct.unpack_from('>II',b,off+12+8*i) for i in range(count)]; dirs=[v for k,v in ix if k==0 or 0x1000<=k<0x1005]; assert len(dirs)==1,'one CodeDirectory expected'
    cms=[off+v for k,v in ix if k==0x10000]; assert all(struct.unpack_from('>I',b,c+4)[0]==8 for c in cms),'signed with a certificate, not ad hoc'
    cd=off+dirs[0]; magic,length,_,flags,ho,_,special,pages,limit=struct.unpack_from('>9I',b,cd); assert magic==0xfade0c02 and flags==2 and limit==off
    hs,ht,_,shift=b[cd+36:cd+40]; assert (hs,ht)==(32,2) and pages==(limit+(1<<shift)-1)>>shift
    changed=[]
    for i in range(pages):
        h=H(bytes(b[i<<shift:min((i+1)<<shift,limit)])); at=cd+ho+32*i
        if b[at:at+32]!=h: changed.append(i); b[at:at+32]=h
    return bytes(b),H(bytes(b[cd:cd+length]))[:20].hex(),changed
if __name__=='__main__':
    if sys.argv[1]=='--resign':
        out,h,changed=resign(open(sys.argv[2],'rb').read()); open(sys.argv[3],'wb').write(out); print(h,len(changed),'pages'); sys.exit()
    if sys.argv[1]=='--check':
        s=open(sys.argv[2],'rb').read(); raw,sig,size=strip(s); ix={struct.unpack_from('>I',sig,12+8*i)[0]:struct.unpack_from('>I',sig,16+8*i)[0] for i in range(struct.unpack_from('>I',sig,8)[0])}
        print('slots',{hex(k):v for k,v in ix.items()},'size',size,'used',struct.unpack_from('>I',sig,4)[0]); cd=sig[ix[0]:]; io=struct.unpack_from('>I',cd,20)[0]; ident=cd[io:cd.index(b'\0',io)].decode(); print(ident,'cd',[hex(x) for x in struct.unpack_from('>9I',cd,0)],cd[36:88].hex())
        ent=None
        if 5 in ix: ent=sig[ix[5]+8:ix[5]+struct.unpack_from('>I',sig,ix[5]+4)[0]]; print(ent)
        if 7 in ix: print('der',sig[ix[7]:ix[7]+struct.unpack_from('>I',sig,ix[7]+4)[0]].hex())
        out,h=build(raw,ident,ent,size); print('cdhash',h,'IDENTICAL' if out==s else 'DIFFERENT, first at %#x of %#x (sig at %#x)'%(next(i for i in range(min(len(s),len(out))) if s[i]!=out[i]),len(s),len(raw))); sys.exit(out!=s)
    out,h=build(open(sys.argv[1],'rb').read(),sys.argv[3],open(sys.argv[4],'rb').read() if len(sys.argv)>4 else None); open(sys.argv[2],'wb').write(out); print(h)
