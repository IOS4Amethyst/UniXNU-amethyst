"""merge.py CURRENT_ADDON NEW_DRIVER_ADDON OUT: the current addon with the driver's own files (those CI packs) taken from the new one."""
import importlib.util,sys,hashlib,os
s=importlib.util.spec_from_file_location('t',os.environ['AMETHYST_BOARD']+'/scripts/bringup-24A446/addon-trustcache.py');t=importlib.util.module_from_spec(s);s.loader.exec_module(t)
cur,new=(open(p,'rb').read() for p in sys.argv[1:3]); a,b=t.addon_files(cur),t.addon_files(new)
drv=lambda n:n.startswith('addons/')
extra=[n for n in b if n not in a]; gone=[n for n in a if drv(n) and n not in b]
print('new driver addon:',len(b),'files; not in current:',extra,'; current driver files missing from new:',gone)
print('non-driver files in the new one:',[(n,b[n]==a.get(n)) for n in b if not drv(n)])
if '--force' not in sys.argv: assert not extra and not gone
m={n:(b[n] if drv(n) and n in b else a[n]) for n in a}
print('changed:',[(n,len(a[n][1]),len(m[n][1])) for n in a if a[n]!=m[n]])
out=t.build_addon(m,t.addon_packed(cur)); assert t.addon_files(out)==m; open(sys.argv[3],'wb').write(out); print(len(out),hashlib.sha256(out).hexdigest())
