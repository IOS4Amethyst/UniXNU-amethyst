#!/bin/bash
# usage: run.sh LOG   (LOG is a name in .scratch/localbuild)
. "$(dirname "${BASH_SOURCE[0]}")/env.sh"
cd $AMETHYST_ROOT/.scratch/localbuild
export UNIXNU_TOOLCHAIN=$AMETHYST_ROOT/.scratch/ownclang/prefix PATH=$AMETHYST_ROOT/.scratch/ownclang/shims:$PATH
# After a kernel patch changes, xnu-work is made anew and the reference step would run before build-xnu-4k-baseline.sh adapts it to Linux.
TREE=$(ls -d dev/unixnu-core/out/amethyst/*/ios27_data_16k/tree)
( for i in $(seq 600); do sleep 1; grep -q 'archive-02' "$1" 2>/dev/null || continue
  grep -q '((defined(__apple_build_version__)' $TREE/.cache/xnu-work/osfmk/arm64/corecrypto/arm64_isa_compatibility.h && ( cd $TREE && python3 scripts/linux/prepare-xnu.py source ) >/dev/null 2>&1
  exit; done ) & 
rm -f "$1"
export AMETHYST_VIDEO=${AMETHYST_VIDEO-1} ARM_SMMU_4K_DIR=${ARM_SMMU_4K_DIR:-$AMETHYST_ROOT/.scratch/gpu-src/ArmSmmu4K}
nice -n 10 "$AMETHYST_TOOLS/build.sh" build > "$1" 2>&1; r=$?
grep "^== kernel" "$1" | tail -2
if [ $r != 0 ]; then grep -A14 "compiler/linker errors" "$1" | cut -c1-300; tail -12 "$(ls -t dev/unixnu-core/out/amethyst/*/ios27_data_16k/logs/*.log | head -1)" | cut -c1-400; else tail -5 "$1"; fi
exit $r
