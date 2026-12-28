#!/bin/bash
# usage: verify-all.sh BUILDLOG OUTREF PREPDIR
# After run.sh: prelink with the Mac-built reference, prepare the kernel, then every check against the Mac kernel, in parallel. Names are under localbuild/ and .scratch/.
. "$(dirname "${BASH_SOURCE[0]}")/env.sh"
R=$AMETHYST_ROOT; S=$R/.scratch; L=$S/localbuild; cd "$L" || exit 1; T=$(mktemp -d); G=$1 O=$L/$2 P=$S/$3; MAC=$S/kprep-mac5/kernel.macho; bad=0
[ ! -e "$O" ] && [ ! -e "$P" ] || { echo "output exists"; exit 1; }
grep -q 'Incomplete pairing' "$G" || { echo "FAIL build did not reach the expected stop"; grep -m5 'error:' "$G" | cut -c1-300; tail -4 "$G" | cut -c1-300; exit 1; }
CI=$(ls -d $S/ci-50965664623/x/unixnu-core/out/amethyst/*/ios27_data_16k); LO=$(ls -d $L/dev/unixnu-core/out/amethyst/*/ios27_data_16k); N=tree/build/xnu/ios-obj/RELEASE_ARM64_BCM2837/mach.release.bcm2837.unstripped.noctf
[ "$LO/$N" -nt "$G" ] || [ $(( $(stat -c %Y "$G") - $(stat -c %Y "$LO/$N") )) -lt 3600 ] || { echo "FAIL kernel object older than this build"; exit 1; }
export BUILDLOG=$L/$G; "$AMETHYST_TOOLS/prelink.sh" "$CI/tree/build/xnu/fileset-reference/$(basename $N)" "$O" > $T/prelink 2>&1 || { echo "FAIL prelink"; tail -5 $T/prelink | cut -c1-300; exit 1; }
tail -2 $T/prelink | cut -c1-200; cp $O/kernel.{macho,json,map.json} $LO/kernel/; mkdir -p "$P"
(cd $S && python3 "$AMETHYST_BOARD/scripts/bringup-24A446/prepare-d94-kernel.py" --ref-ci ci-50598235642.r7O5/out --ref-shipped ufp-gpu27/kprep/kernel.macho --no-trust --other-compiler --new-ci localci --out $P/kernel.macho) > $T/prep 2>&1 || { echo "FAIL prepare"; tail -5 $T/prep; exit 1; }
echo "raw $(sha256sum $O/kernel.macho | cut -c1-8) prepared $(sha256sum $P/kernel.macho | cut -c1-8)"
run() { local n=$1; shift; ( "$@" > $T/$n 2>&1; echo $? > $T/$n.rc ) & }
run ptrauth timeout 170 python3 $AMETHYST_TOOLS/checks/check-ptrauth.py $MAC $P/kernel.macho
run member-pointers timeout 170 python3 -P $AMETHYST_TOOLS/checks/check-member-pointers.py $MAC $P/kernel.macho
run darwinboot timeout 170 python3 -I $AMETHYST_BOARD/scripts/bringup-24A446/check-darwinboot-load.py $P/kernel.macho
run page-size bash -c "cd dev && timeout 170 python3 scripts/check-page-size.py kernel --tree $LO/tree --defconfig ios27_data_16k_defconfig"
run gpu-link bash -c "cd dev && timeout 170 python3 scripts/prepare-d94-gpu-link.py verify --core unixnu-core"
run kext-targets timeout 170 python3 $AMETHYST_TOOLS/checks/used.py $2 $CI
run vtables timeout 170 python3 $AMETHYST_TOOLS/checks/vt.py $CI/$N $LO/$N
run functions timeout 170 python3 -P $AMETHYST_TOOLS/checks/check-functions.py $CI/$N $LO/$N
run kalloc timeout 170 python3 $AMETHYST_TOOLS/checks/lay.py $CI/$N $LO/$N
wait
for n in ptrauth member-pointers darwinboot page-size gpu-link kext-targets vtables functions kalloc; do c=$(cat $T/$n.rc); [ $c = 0 ] || bad=1; echo "== $n rc $c"; grep -v '^  ' $T/$n | tail -6 | cut -c1-230; done
exit $bad
