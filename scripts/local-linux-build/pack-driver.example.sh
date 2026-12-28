#!/bin/bash
# Example: the script that made gpu42-16kaud100-saved. Copy it and change the driver commit, the names and the checks.
# usage: pack-kaud100.sh RUN [REPO]   driver df92479 (no hiding test, dot level with the hole) on the everyday saved image as ufp-kaud100-base, then the image
set -euo pipefail
. "$(dirname "${BASH_SOURCE[0]}")/env.sh"
cd "$AMETHYST_ROOT/.scratch"; O=gpu-kaud100; B=addons/NativeAdrenoMetal.bundle; T=$AMETHYST_BOARD/scripts/bringup-24A446/addon-trustcache.py
mkdir -p $O/dl; [ -s $O/mark/trace-steps ]; gh run download $1 -R ${2:-IOS4Amethyst/UniXNU-amethyst} -D $O/dl
if [ -d $O/dl/d94-nm-laptop ]; then mkdir $O/x; mv $O/dl/d94-nm-laptop $O/x/d94-nm   # private repository: not encrypted
else
umask 077; K=$(mktemp); trap 'rm -f $K' EXIT
tr -d '\r\n' < "${AMETHYST_PASSPHRASE_FILE:?a mode 600 file with the CI artifact passphrase}" > $K
mkdir $O/x; openssl enc -d -aes-256-cbc -pbkdf2 -iter 200000 -in $O/dl/d94-nm-encrypted/d94-nm.tar.gz.enc -pass file:$K | tar xz --no-same-owner -C $O/x; rm -f $K; umask 022
fi
grep -qx success $O/x/d94-nm/job-status.txt; (cd $O/x/d94-nm; [ "$(sha256sum d94-nm.addon | cut -d" " -f1)" = "$(cut -d" " -f1 addon.sha256)" ])
cat $O/x/d94-nm/{job-status.txt,pins.txt,addon.sha256,codesign.txt,lipo.txt}; grep -q df924798572a53e0ad04116ff3d34d2865f3866f $O/x/d94-nm/pins.txt
python3 "$AMETHYST_TOOLS/merge-addon.py" gpu-kaud27/colour-shaders.gpuaddon $O/x/d94-nm/d94-nm.addon $O/upstream.gpuaddon --force
V=vendor-wifi-amethyst; python3 $T adddir $O/upstream.gpuaddon $O/driver.gpuaddon $B gpu-kaud100/mark
python3 $T addfiles $O/driver.gpuaddon $O/kaud100.gpuaddon $V/bd_o16u.elf $V/bd_o16ugl.elf $V/bd_o16uin.elf $V/regdb_xiaomi.bin
python3 $T replace gpu-kaud42/kaud42.gpuaddon $O/kaud100.gpuaddon gpu-kaud42/kaud42.tc $O/kaud100.tc
python3 -P - <<'E'
import importlib.util,re,hashlib
s=importlib.util.spec_from_file_location('t',__import__('os').environ['AMETHYST_BOARD']+'/scripts/bringup-24A446/addon-trustcache.py');t=importlib.util.module_from_spec(s);s.loader.exec_module(t)
r=lambda p:open(p,'rb').read()
ra,rb_=r('gpu-kaud42/kaud42.gpuaddon'),r('gpu-kaud100/kaud100.gpuaddon'); a,b=t.addon_files(ra),t.addon_files(rb_)
ch=[n for n in a if a[n]!=b.get(n)]; print('changed',ch,'new',[n for n in b if n not in a],'gone',[n for n in a if n not in b]); assert set(b)-set(a)=={'addons/NativeAdrenoMetal.bundle/trace-steps','bd_o16u.elf','bd_o16ugl.elf','bd_o16uin.elf','regdb_xiaomi.bin'} and not set(a)-set(b)
B='addons/NativeAdrenoMetal.bundle/'
assert B+'log-shaders' in b and b'source library' in b[B+'NativeAdrenoMetal'][1]
rev=lambda d:set(re.findall(rb'air-to-nir-v\d+[\w.+-]*mesa-[0-9a-f]{40}',d))
x,y=rev(a[B+'NativeAdrenoMetal'][1]),rev(b[B+'NativeAdrenoMetal'][1]); assert x and x==y,(x,y)
assert b'no device: ' in b[B+'NativeAdrenoMetal'][1] and b'MediaRemoteUI' in b[B+'NativeAdrenoMetal'][1] and b'RBDevice' in b[B+'NativeAdrenoMetal'][1] and b'no lib' in b[B+'NativeAdrenoMetal'][1]
assert hashlib.sha256(b[B+'air-cache.nmpack'][1]).digest()==hashlib.sha256(r('shaderpack/ship/air-cache.nmpack')).digest()
pa,pb=t.addon_packed(ra),t.addon_packed(rb_); assert not [n for n in pa if a[n]==b[n] and pa[n]!=pb[n]]
assert b'nm-lrz=0' in b[B+'NativeAdrenoMetal'][1]
assert b'no block layout' in b[B+'NativeAdrenoMetal'][1]
assert b'gpu-web' in b[B+'NativeAdrenoMetal'][1] and b'gpu-bb' in b[B+'NativeAdrenoMetal'][1]
assert b'WebGL 2 offered' in b[B+'NativeAdrenoMetal'][1] and b'bg watching' in b[B+'NativeAdrenoMetal'][1] and b'RB_DISABLE_GPU' in b[B+'NativeAdrenoMetal'][1] and b'left out, ' in b[B+'NativeAdrenoMetal'][1] and b'slow msl' in b[B+'NativeAdrenoMetal'][1]
assert b'SBRecordingIndicatorAboveBlankingWindow' in b[B+'NativeAdrenoMetal'][1] and b'SBR %.30s' in b[B+'NativeAdrenoMetal'][1] and b'interSensorRegionInWindowSpace' in b[B+'NativeAdrenoMetal'][1] and b'_highLevelMagiciansCurtainView' in b[B+'NativeAdrenoMetal'][1]
assert b'island-steps' not in b[B+'NativeAdrenoMetal'][1] and b'SBW %u' not in b[B+'NativeAdrenoMetal'][1],'test code still in the driver'
cur=t.addon_packed(r('addon-kaud94/kaud94.gpuaddon')); assert set(cur)==set(pb) and all(cur[n]==pb[n] for n in cur if not n.startswith(B)),'differs from kaud94 outside the driver'
print('add-on checks pass')
E
python3 $T show $O/kaud100.gpuaddon $O/kaud100.tc | tail -12
[ -s kprep-local79/kernel.macho ]
N=ufp-kaud100-base; mkdir $N; cp ufp-kaud94-base/{payload.fat,unixnu.toml} $N/
for e in gpuaddon trustcache; do F=$O/kaud100.gpuaddon; [ $e = trustcache ] && F=$O/kaud100.tc
mcopy -o -i $N/payload.fat $F ::/EFI/UniXNU/Payloads/kernel.macho.$e; mcopy -i $N/payload.fat ::/EFI/UniXNU/Payloads/kernel.macho.$e - | cmp - $F; done
echo "base $N ready"
TOUCH_TEST=1 UEFI_FD=$PWD/uefi-ui/fw-simple.fd "$AMETHYST_TOOLS/pack.sh" gpu42-16kaud100-saved ufp-kaud100-base kprep-local79 adt-mem6 frozen-seed-kaud74/scratch-data.img
cd ..; python3 -P "$AMETHYST_TOOLS/compare-images.py" staging/amethyst-d94-gpu42-16kaud94-saved/*.img staging/amethyst-d94-gpu42-16kaud100-saved/*.img
echo "image kaud100 done"
