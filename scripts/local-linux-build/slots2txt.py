import sys,re,glob
f=glob.glob(sys.argv[1]+'/untagged*/slots.txt')[0]; t='?'; seen=set()
o=open(sys.argv[2],'w')
for l in open(f,errors='replace'):
    m=re.match(r'#slot \d+ t=(\d+)s',l)
    if m: t=m[1]; continue
    l=l.rstrip('\n')
    if l in seen: continue
    seen.add(l); o.write(t+' '+l+'\n')
print(len(seen),'distinct rows, last t',t)
