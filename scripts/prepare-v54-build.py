#!/usr/bin/env python3
"""Prepare a disposable CI checkout for a kernel-only iOS 27.2.1 (24B156) audit on the iPhone18,2 (V54AP) donor.

The D94 recipe of prepare-d94-build.py on the donor that dddqmmx/UniXNU-diting boots on SM8475 hardware. The reviewed
fileset fixture is UniXNU-diting's (54b7cd5, patches/components-ios27/xnuprelink-conservative-reference.patch, the new file
fixtures/fileset-24B156-symbols.json), copied unchanged to scripts/fixtures/fileset-24B156-v54ap-donor.json. Here it gets the
bindings amethyst reviewed on D94 for the same functions:

- task+0x6a8 getter: the sanitizer bitmask, not task_is_privileged (d94-reviewed-additions.json); UniXNU-diting binds it to
  _task_is_privileged.
- the four Image4 monitor helpers after kernel_image4_monitor_trap (selectors 0x34-0x37, 120/108/32/24 bytes, the D94 sizes):
  the no-monitor shims of native-d94-ios27-shims.patch; UniXNU-diting binds them to the native kernel_image4_* functions.

The source-storage archive needs this profile's verified root policies in scripts/policies/ios-27.2.1-24B156-v54ap (the
v54ap run of ios27-root-policies.yml), as the D94 build needs the D94 ones.
"""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import tomllib

NAME = 'ios-27.2.1-24B156-v54ap'
KERNELCACHE = 'f6f31ac427bed2cdcf1353a6d84e3c2897354a86b2cc708f0e330a99be9a5939'
FIXTURE_SHA = '8ac730ae1c3f9d8b6716f033dfe8b493f1fc91dd7963fd7ad43c1a3eb1453422'
OS_UUID = '2913A3C9-CACD-44DB-A47E-90F19C3610A5'
# original -> (size, UniXNU-diting's binding, amethyst's binding)
REBIND = {
    '0xfffffe000ac61d00': (12, '_task_is_privileged', '_unixnu_task_get_sanitizer_config'),
    '0xfffffe000b188408': (120, '_kernel_image4_set_nonce', '_unixnu_d94_image4_unavail_beac'),
    '0xfffffe000b188480': (108, '_kernel_image4_roll_nonce', '_unixnu_d94_image4_unavail_bf24'),
    '0xfffffe000b1884ec': (32, '_kernel_image4_copy_nonce', '_unixnu_d94_image4_unavail_bf90'),
    '0xfffffe000b18850c': (24, '_kernel_image4_execute_object', '_unixnu_d94_image4_unavail_bfb0'),
}
SERIES = ('native-kernel-stack-shift.patch', 'native-release-panic-hook.patch', 'native-d94-sanitizer.patch',
          'native-lockdown-public-state.patch', 'native-pid1-exit-diagnostic.patch', 'native-union-root-checkdirs.patch',
          'native-ui-exit-attribution.patch', 'native-ui-fault-capture.patch', 'native-d94-release-display.patch',
          'native-microuptime-precision.patch', 'native-d94-ios27-shims.patch', 'native-d94-dataprotect.patch',
          'native-d94-cpu-idle.patch', 'native-d94-launch-policy.patch')


def fixture(device):
    raw = (device / 'scripts/fixtures/fileset-24B156-v54ap-donor.json').read_bytes()
    assert hashlib.sha256(raw).hexdigest() == FIXTURE_SHA, 'fixture changed; review it again'
    f = json.loads(raw)
    assert f['inputs'] == {'kernelcache_sha256': KERNELCACHE, 'entry': 'com.apple.kernel'}
    assert (len(f['functions']), len(f['data']), len(f['sites'])) == (420, 18, 1)
    assert f['sites'][0]['native_symbol'] == '_unixnu_kernel_stack_shift'
    seen = set()
    for entry in f['functions']:
        if entry['original'] in REBIND:
            size, theirs, ours = REBIND[entry['original']]
            assert (entry['original_size'], entry['native_symbol']) == (size, theirs), entry['original']
            entry['native_symbol'] = ours
            entry['evidence'] += (f' [amethyst: bound to {ours} as for the same D94 function (d94-reviewed-additions.json);'
                                  f' UniXNU-diting binds {theirs}.]')
            seen.add(entry['original'])
    assert seen == set(REBIND)
    return f


def board(device):
    path = device / 'board.toml'
    t = path.read_text()

    def swap(old, new):
        nonlocal t
        assert t.count(old) == 1, old
        t = t.replace(old, new)

    swap('"ArmDTPlatform", "ArmCpu", "SoftwareAES"', '"ArmDTPlatform", "ArmCpu", "GopFramebuffer", "SoftwareAES"')
    d94 = '"ios-27.0.1-24A446-d94ap" = "amethyst_defconfig"'
    swap(d94, d94 + f'\n"{NAME}" = "amethyst_defconfig"')
    swap('"os:configs/ipados.config"', '"os:configs/ios.config"')
    swap('  "component:AppleKeyStoreState",',
         '  "component:AppleKeyStoreState",\n  "build-gop-legacy-display-27.py",\n  "build-fileset-release-reference.py --tree . --lto",')
    storage = '--policy-dir scripts/policies/ios-27.0.1-24A446"'
    swap(storage, storage.replace('ios-27.0.1-24A446', NAME))
    swap('root_match_volume_uuid = "E89DE0E4-B66C-425D-BCD1-90F637F43F1F"', f'root_match_volume_uuid = "{OS_UUID}"')
    b = tomllib.loads(t)
    assert b['board']['soc'] == 'SM7635' and b['payload']['adt']['persistent_data'] is False
    assert 'sheng-data-persist=0' in b['payload']['kernel_args']
    assert b['package']['defconfig'][NAME] == 'amethyst_defconfig'
    path.write_text(t)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--core', type=Path, required=True)
    p.add_argument('--device', type=Path, required=True)
    a = p.parse_args()
    if not (a.core / 'kits/XnuPrelink/fileset_match.py').is_file():
        raise SystemExit('Initialize the pinned kits/XnuPrelink submodule before preparing the donor fixture')
    if not (a.device / 'scripts/policies' / NAME).is_dir():
        raise SystemExit(f'Install the verified {NAME} root policies in scripts/policies/{NAME} first')
    shutil.copytree(a.device / 'profiles/os' / NAME, a.core / 'profiles/os' / NAME)
    # The explicit unencrypted ephemeral Data contract, as prepare-d94-build.py.
    generator = a.core / 'scripts/unixnu/devicetree.py'
    text = generator.read_text()
    old = "for name in ('defaults', 'options', 'product', 'buttons'):"
    assert text.count(old) == 1
    generator.write_text(text.replace(old, "for name in ('defaults', 'options', 'product', 'buttons', 'filesystems'):"))
    f = fixture(a.device)
    (a.core / 'kits/XnuPrelink/fixtures/fileset-24B156-v54ap-symbols.json').write_text(json.dumps(f, indent=2) + '\n')
    board(a.device)
    series = a.device / 'patches/xnu/series'
    text = series.read_text()
    assert 'native-kernel-stack-shift.patch' not in text
    series.write_text(text.rstrip() + '\n' + '\n'.join(SERIES) + '\n')
    print(f'PASS: V54 kernel-only checkout; {len(f["functions"])} function/{len(f["data"])} data anchors, '
          f'{len(REBIND)} rebound to amethyst shims; SM7635/RAM-only retained')
    print('NOT PAYLOAD READY: the 24B156 Data seed and hardware qualification are separate')


if __name__ == '__main__':
    main()
