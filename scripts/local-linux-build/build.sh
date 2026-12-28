#!/bin/bash
# Local Linux run of ios27-kernel.yml (gpu_full_link, d94ap, 16K). usage: build.sh prep|build
set -euo pipefail
. "$(dirname "${BASH_SOURCE[0]}")/env.sh"
ROOT=$AMETHYST_ROOT; W=$ROOT/.scratch/localbuild; D=$W/dev; C=$D/unixnu-core
export GITHUB_WORKSPACE=$D DEFCONFIG=ios27_data_16k_defconfig OS_PROFILE=ios-27.0.1-24A446-d94ap
export UNIXNU_KERNELCACHE=$ROOT/.scratch/amethyst-d94ap-stage/core/out/ipsw/24A446/kernelcache.decompressed
export GH_TOKEN=$(gh auth token) GITHUB_TOKEN=$(gh auth token)
cd $D
if [ "$1" = prep ]; then
  while read -r sha path; do git -C unixnu-core update-index --cacheinfo 160000,$sha,$path; done <<'P'
e47c1b8de169cd2bd0b885c7d85e433010e3cdf2 drivers/GopFramebuffer
4be2d7eb05ef5a98126c91e0302c149140c0e3e1 drivers/RamBlock
42ff83e08b2265fe741d4adaf084bebe003452ba drivers/AppleKeyStoreState
P
  python3 scripts/check-page-size.py defconfigs
  git -C unixnu-core submodule update --init --recursive kits/XnuPrelink
  python3 scripts/prepare-d94-build.py --core unixnu-core --device .
  run=$(python3 scripts/prepare-d94-gpu-link.py run-id); mkdir -p $W/gpu
  [ -f $W/gpu/d94-gpu-qualification-$run.tar.gz.enc ] || gh release download gpu-qualification-d94-20261221 -R IOS4Amethyst/UniXNU-amethyst -p "d94-gpu-qualification-$run.tar.gz.enc" -D $W/gpu
  # the secret goes from its file to this process's environment only
  ARTIFACT_PASSPHRASE=$(tr -d '\r\n' < "${AMETHYST_PASSPHRASE_FILE:?a mode 600 file with the CI artifact passphrase}") \
    python3 scripts/prepare-d94-gpu-link.py prepare --core unixnu-core --device . --encrypted $W/gpu/d94-gpu-qualification-$run.tar.gz.enc --inputs $W/gpu-link
  mkdir -p scripts/policies/ios-27.0.1-24A446-d94ap; cp -r $W/policies/. scripts/policies/ios-27.0.1-24A446-d94ap/
  python3 - <<'PY'
import os, tomllib
from pathlib import Path
p = Path('board.toml'); t = p.read_text()
old = '--policy-dir scripts/policies/ios-27.0.1-24A446"'
assert t.count(old) == 1
t = t.replace(old, '--policy-dir scripts/policies/ios-27.0.1-24A446-d94ap"')
o, d = os.environ['OS_PROFILE'], os.environ['DEFCONFIG']
cur = tomllib.loads(t)['package']['defconfig'][o]
n = f'"{o}" = "{cur}"'; assert t.count(n) == 1
p.write_text(t.replace(n, f'"{o}" = "{d}"'))
PY
  cd $C; ./unixnu defconfig $DEFCONFIG --os $OS_PROFILE -D $D
  cd $D; python3 scripts/check-page-size.py core --core unixnu-core --defconfig $DEFCONFIG --os $OS_PROFILE
  echo PREP-OK
else
  cd $C; ./unixnu build kernel --os $OS_PROFILE -D $D
  cd $D; T=$C/out/amethyst/$OS_PROFILE/${DEFCONFIG%_defconfig}
  python3 scripts/check-page-size.py kernel --defconfig $DEFCONFIG --tree $T/tree
  python3 scripts/prepare-d94-gpu-link.py verify --core unixnu-core
  sha256sum $T/kernel/kernel.macho; echo BUILD-OK
fi
