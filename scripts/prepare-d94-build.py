#!/usr/bin/env python3
"""Prepare a disposable CI checkout for a kernel-only D94 migration audit."""
import os
import argparse
import hashlib
import json
from pathlib import Path
import tomllib
import shutil
import subprocess

p = argparse.ArgumentParser(description=__doc__)
p.add_argument('--core', type=Path, required=True)
p.add_argument('--device', type=Path, required=True)
a = p.parse_args()
if not (a.core / 'kits/XnuPrelink/fileset_match.py').is_file():
    raise SystemExit('Initialize the pinned kits/XnuPrelink submodule before preparing the donor fixture')
# Upstream XnuPrelink cd0725b, until the pin contains it: without it a kernel whose __DATA no longer fits the collection's hangs at startup.
marker = (a.device / 'patches/xnuprelink/prelink-data-marker.patch').resolve()
if 'Zero-sized marker stays at the start of root __DATA' not in (a.core / 'kits/XnuPrelink/fileset_layout.py').read_text():
    subprocess.run(['git', 'apply', str(marker)], cwd=a.core / 'kits/XnuPrelink', check=True)
name = 'ios-27.0.1-24A446-d94ap'
source = a.device / 'profiles/os' / name
shutil.copytree(source, a.core / 'profiles/os' / name)
# Reuse typed platform-node generation for the explicit unencrypted ephemeral
# Data contract. Do not claim SEP protection or apply this to persistent Data.
generator = a.core / 'scripts/unixnu/devicetree.py'
text = generator.read_text()
old = "for name in ('defaults', 'options', 'product', 'buttons'):"
assert text.count(old) == 1
generator.write_text(text.replace(old, "for name in ('defaults', 'options', 'product', 'buttons', 'filesystems'):"))
raw = (a.device / 'scripts/fixtures/fileset-24A446-d94ap-donor.json').read_bytes()
assert hashlib.sha256(raw).hexdigest() == 'e0e6f72793fd4d27275d677dbb80faaa781af12284c5fdda4f1ec16e1ee54f0a'
f = json.loads(raw)
assert f['inputs']['kernelcache_sha256'] == 'fa07057bf34f33af1ec26681ad0c87c13e5aaa548a300740eddb0e92876e5f95'
assert (len(f['functions']), len(f['data'])) == (173, 22)
# Bitmask getter is NOT native boolean task_is_privileged. Four data pins are
# outside com.apple.kernel. Keep these unresolved rather than silently misbind.
f['functions'] = [x for x in f['functions'] if x['original'] != '0xfffffff00ac11bd8']
bad = {'0xfffffff007ec40c0', '0xfffffff007ec40c8', '0xfffffff007ec4150', '0xfffffff007ef16c8'}
f['data'] = [x for x in f['data'] if x['original'] not in bad]
assert (len(f['functions']), len(f['data'])) == (172, 18)
additions = json.loads(Path(__file__).with_name('d94-reviewed-additions.json').read_text())
assert additions['inputs'] == f['inputs']
for kind in ('functions', 'data'):
    assert not ({x['original'] for x in f[kind]} & {x['original'] for x in additions[kind]})
    f[kind].extend(additions[kind])
(a.core / 'kits/XnuPrelink/fixtures/fileset-24A446-d94ap-symbols.json').write_text(json.dumps(f, indent=2) + '\n')
board = a.device / 'board.toml'
t = board.read_text()
needle = '"ArmDTPlatform", "ArmCpu", "SoftwareAES"'
assert t.count(needle) == 1
t = t.replace(needle, '"ArmDTPlatform", "ArmCpu", "GopFramebuffer", "SoftwareAES"')
needle = '"ios-27.0.1-24A446-d94ap" = "amethyst_defconfig"'
assert t.count(needle) == 1
needle = '"os:configs/ipados.config"'
assert t.count(needle) == 1
t = t.replace(needle, '"os:configs/ios.config"')
needle = '  "component:AppleKeyStoreState",'
assert t.count(needle) == 1
t = t.replace(needle, needle + '\n  "build-gop-legacy-display-27.py",\n  "build-fileset-release-reference.py --tree . --lto",')
t = t.replace('root_match_volume_uuid = "E89DE0E4-B66C-425D-BCD1-90F637F43F1F"', 'root_match_volume_uuid = "E3F4AED0-4454-4D5B-833C-E27E99C4F67B"')
b = tomllib.loads(t)
assert b['board']['soc'] == 'SM7635' and b['payload']['adt']['persistent_data'] is False
assert 'sheng-data-persist=0' in b['payload']['kernel_args']
board.write_text(t)
series = a.device / 'patches/xnu/series'
text = series.read_text()
assert 'native-kernel-stack-shift.patch' not in text
series.write_text(text.rstrip() + '\nnative-kernel-stack-shift.patch\nnative-release-panic-hook.patch\nnative-d94-sanitizer.patch\nnative-lockdown-public-state.patch\nnative-pid1-exit-diagnostic.patch\nnative-union-root-checkdirs.patch\nnative-ui-exit-attribution.patch\nnative-ui-fault-capture.patch\nnative-d94-release-display.patch\nnative-microuptime-precision.patch\nnative-d94-ios27-shims.patch\nnative-d94-dataprotect.patch\nnative-d94-cpu-idle.patch\nnative-d94-amp.patch\nnative-d94-edge-matrix.patch\nnative-d94-launch-policy.patch\nnative-d94-exit-ring.patch\nnative-d94-user-sessions.patch\n')
# 16K kernels take the trust-cache acceptance in source; 4K ones keep the post-link branch (prepare-d94-kernel.py)
# and byte-identical code, so the patch is only in a 16K build's series.
if os.environ.get('DEFCONFIG', '').endswith('_16k_defconfig'):
    series.write_text(series.read_text() + 'native-d94-16k-trustcache.patch\n')
print(f'PASS: D94 kernel-only checkout;{len(f["functions"])}function/{len(f["data"])}data anchors; SM7635/RAM-only retained')
print('NOT PAYLOAD READY: install matching verified D94 policies and Data; phone roots require separate authorization')
