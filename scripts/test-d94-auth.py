#!/usr/bin/env python3
"""Offline check: the D94 (amethyst) iOS auth-compat XNU patches are self-contained, default-off and ordered.

Not a boot test. Verifies the four OS-profile patches in the D94 profile:

  vm-apple-protect-decrypt-err.patch   (unchanged: KERN_MEMORY_ERROR is a fatal fault)
  owner-compat-inject.patch            (AppleAuthStore rules gated on /chosen amethyst-ios-auth-compat=1
                                        and amethyst-ios-store-compat=1)
  ios-auth-compat-addon-mount.patch    (add-on mounts gated, per-file target checks)
  amethyst-jetsam-floor.patch          (Jetsam memory-limit floor in MiB from /chosen amethyst-jetsam-floor,
                                        default off; kaud175 killed unixnu-sapd at InactiveHard 6 MB)

The patches are applied in the D94 series order to a temporary copy of a patched XNU tree when
--xnu is given (or .scratch/xnu-12377.121.6 beside the board); without one only the static
checks run. Host only: no build, no phone.
"""
import argparse
import shutil
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PROFILE = ROOT / 'profiles/os/ios-27.0.1-24A446-d94ap'
PATCHES = PROFILE / 'patches/xnu-12377'
SERIES = PROFILE / 'patches/xnu/series'

parser = argparse.ArgumentParser()
parser.add_argument('--xnu', type=Path)
args = parser.parse_args()

# 1. The three patch files exist inside the profile (self-contained: the newer core ref the
#    ios27-kernel workflow pins by default has neither the ipados auth patches nor the macOS one).
vm = PATCHES / 'vm-apple-protect-decrypt-err.patch'
owner = PATCHES / 'owner-compat-inject.patch'
mount = PATCHES / 'ios-auth-compat-addon-mount.patch'
for path in (vm, owner, mount):
    assert path.is_file(), path

# 2. Series order: after the four arch OS patches, before the board device patches appended at
#    build time (prepare-d94-build.py appends native-kernel-stack-shift.patch onwards).
series = [line.strip() for line in SERIES.read_text().splitlines()
          if line.strip() and not line.strip().startswith('#')]
expected = ['arch:../../../patches/xnu-12377/zzz-boot-progress.patch',
            'arch:../../../patches/xnu-12377/darwin26-syscalls.patch',
            'arch:../../../patches/xnu-12377/darwin26-kpi.patch',
            'arch:../../../patches/xnu-12377/darwin26-shared-region.patch',
            '../xnu-12377/vm-apple-protect-decrypt-err.patch',
            '../xnu-12377/owner-compat-inject.patch',
            '../xnu-12377/ios-auth-compat-addon-mount.patch',
            '../xnu-12377/amethyst-jetsam-floor.patch']
assert series == expected, series

# 3. vm-apple-protect-decrypt-err.patch stays the iPadOS original (KERN_MEMORY_ERROR as fatal).
vm_text = vm.read_text()
assert 'retval = (ret == KERN_MEMORY_ERROR) ? KERN_MEMORY_ERROR : KERN_ABORTED;' in vm_text

# 4. owner-compat-inject.patch: the upstream AppleAuthStore apple-auth-store-inject.patch
#    rules, with the iOS (both kern_exec.c and security/mac_base.c) switches taken from the
#    /chosen u32s amethyst-ios-auth-compat and amethyst-ios-store-compat via SecureDT,
#    default 0. macOS branch unchanged.
owner_text = owner.read_text()
assert 'amethyst-ios-auth-compat' in owner_text
assert 'amethyst-ios-store-compat' in owner_text
assert owner_text.count('SecureDTLookupEntry(NULL, "/chosen", &chosen)') >= 4
assert owner_text.count('SecureDTGetProperty(chosen, kIosAuthChosen, &value, &size)') >= 2
assert owner_text.count('SecureDTGetProperty(chosen, kIosStoreChosen, &value, &size)') >= 2
assert 'value != NULL && size == sizeof(uint32_t)' in owner_text
# No boot arg on the iOS branch any more (the macOS branch keeps PE_parse_boot_argn).
assert 'kIosAuthArg' not in owner_text and 'kIosStoreArg' not in owner_text
assert owner_text.count('PE_parse_boot_argn(kCompatRules[i].arg') == 1
assert owner_text.count('PE_parse_boot_argn(kAmfiRules[i].arg') == 1
# macOS defaults stay default-on (int v = 1).
assert 'music-bridge' in owner_text and 'ids-compat' in owner_text and 'airdrop-compat' in owner_text
# mac_base.c adds the device-tree header the SecureDT calls need.
assert '#include <pexpert/device_tree.h>' in owner_text
# The dylib is AppleAuthStore's own name (upstream install name and /usr/lib path).
assert '/usr/lib/libunixnu_apple_auth_store.dylib' in owner_text
assert 'libunixnu_ios_auth_compat.dylib' not in owner_text
# The allowlists are upstream AppleAuthStore's iOS sets (names for the exec rule, csids for AMFI).
for name in ('"mobileactivationd"', '"akd"', '"accountsd"', '"appleaccountd"', '"Preferences"', '"ind"',
             '"familycircled"', '"cdpd"', '"cloudd"', '"bird"', '"cloudphotod"', '"photolibraryd"',
             '"dataaccessd"', '"calaccessd"', '"com.apple.sbd"', '"ProtectedCloudKeySyncing"',
             '"identityservicesd"', '"apsd"', '"AppStore"', '"appstored"', '"amsengagementd"',
             '"storekitd"', '"installd"', '"passd"', '"nehelper"', '"Passwords"'):
    assert name in owner_text, name
for csid in ('"com.apple.akd"', '"com.apple.accountsd"', '"com.apple.identityservicesd"',
             '"com.apple.AppStore"', '"com.apple.installd"', '"com.apple.passd"'):
    assert csid in owner_text, csid
# Both iOS switches are explicit zero defaults (uint32_t u = 0 -> enabled = (u != 0)).
assert owner_text.count('enabled = (u != 0) ? 1 : 0;') >= 4
# The AMFI call 90 grant is a named constant with a shape check (out_ptr non-null and u64-aligned); no bare 0xbfULL.
assert 'kAmfiDyldInsertFlags = 0xbfULL' in owner_text
assert 'flags |= 0xbfULL' not in owner_text
assert 'flags |= kAmfiDyldInsertFlags' in owner_text
assert '(req.out_ptr & (sizeof(uint64_t) - 1)) == 0' in owner_text
# The DYLD_INSERT_LIBRARIES merge sizes its buffer from the actual existing entries (colon per entry), not the old fixed +2.
assert 'sizeof(prefix) + lib_len + 1' in owner_text
assert 'sizeof(prefix) + lib_len + 2' not in owner_text
assert 'capacity += vlen + (vlen ? 1 : 0);' in owner_text
# kern_exec.c has no strstr in scope (the kernel build failed on the implicit declaration): the
# already-present test is a bounded strncmp loop over the value.
assert 'strstr(' not in owner_text
assert 'strncmp(v + i, want_lib, lib_len) == 0' in owner_text

# 5. ios-auth-compat-addon-mount.patch: the whole block is gated on the same /chosen property and
#    each target file is checked before its union mount (no adrenoprobed exposure on default).
mount_text = mount.read_text()
assert 'amethyst-ios-auth-compat' in mount_text
assert 'amethyst-ios-store-compat' in mount_text
assert 'SecureDTLookupEntry(NULL, "/chosen", &chosen)' in mount_text
assert 'SecureDTGetProperty(chosen, "amethyst-ios-auth-compat", &value, &size)' in mount_text
assert 'SecureDTGetProperty(chosen, "amethyst-ios-store-compat", &value, &size)' in mount_text
assert 'if (auth_enabled != 0)' in mount_text
assert 'uint32_t auth_enabled = 0;' in mount_text
assert 'vnode_lookup(auth_lib_file' in mount_text and 'vnode_lookup(auth_bin_file' in mount_text
assert '/private/var/ngpu/lib/libunixnu_apple_auth_store.dylib' in mount_text
assert '/private/var/ngpu/bin/unixnu-anisetted' in mount_text
assert 'libunixnu_ios_auth_compat.dylib' not in mount_text
# The old directory-existence mount without the auth file must be gone (that would expose the GPU
# add-on's bin/adrenoprobed and replace the wifi-bin union).
assert 'vnode_vtype(vp) == VDIR' not in mount_text
assert 'vnode_lookup(auth_lib_source' not in mount_text
assert 'vnode_lookup(auth_bin_source' not in mount_text
# Same read-only union mount helper as the rest of the add-on.
assert mount_text.count('native_gpu_addon_mount(p, scratch, 0x600, auth_lib_source') == 1
assert mount_text.count('native_gpu_addon_mount(p, scratch, 0x600, auth_bin_source') == 1
assert '[ios-auth-compat] lib mount stage=%d status=%d' in mount_text
assert '[ios-auth-compat] bin mount stage=%d status=%d' in mount_text

# 5b. amethyst-jetsam-floor.patch: the Jetsam memory-limit floor from /chosen (default off). The value
#     is the floor in MiB (1..8192; 0, a missing property or a wrong size leaves the kernel alone).
#     kaud175: iOS 27 killed unixnu-sapd at InactiveHard 6 MB 107 s after boot because the job plist's
#     JetsamProperties dict is no longer honoured (launchd reads Active/Inactive{Soft,Hard}MemoryLimit
#     top-level) and the OS jetsamproperties database is on the sealed volume.
jetsam = PATCHES / 'amethyst-jetsam-floor.patch'
assert jetsam.is_file(), jetsam
jetsam_text = jetsam.read_text()
assert 'amethyst-jetsam-floor' in jetsam_text
assert 'SecureDTLookupEntry(NULL, "/chosen", &chosen)' in jetsam_text
assert 'SecureDTGetProperty(chosen, "amethyst-jetsam-floor", &value, &size)' in jetsam_text
assert 'size == sizeof(uint32_t)' in jetsam_text
assert 'memstat_set_memlimits_locked' in jetsam_text
assert 'active_limit' in jetsam_text and 'inactive_limit' in jetsam_text
assert '#include <pexpert/device_tree.h>' in jetsam_text
# It must not be DEVELOPMENT||DEBUG only: the amethyst kernel is a RELEASE kernel (fuxi's floor was).
added_code = '\n'.join(line[1:] for line in jetsam_text.splitlines()
                      if line.startswith('+') and not line.startswith('+++'))
assert '#if DEVELOPMENT' not in added_code and '#ifdef DEVELOPMENT' not in added_code, \
    'the amethyst kernel is RELEASE'
assert 'PE_parse_boot_argn' not in jetsam_text, 'the floor is a /chosen property, not a boot arg'
assert '8192' in jetsam_text, 'range check'
# The value defaults to off: a static that starts at -1 (not yet looked up) and is only set from
# the property (0 when it is missing, zero or out of range).
assert 'static int32_t amethyst_jetsam_floor_mb = -1;' in jetsam_text
assert '"amethyst-jetsam-floor"' in jetsam_text

# 6. Apply the patches in series order on a patched tree when one is available.
xnu = args.xnu
if xnu is None:
    local = ROOT.parent / 'xnu-12377.121.6'
    xnu = local if (local / '.git').is_dir() else None
if xnu is not None:
    inputs = ROOT.parent / 'd94-xnu-inputs.json'
    if inputs.is_file():
        import json
        with tempfile.TemporaryDirectory(prefix='d94-auth-') as directory:
            tree = Path(directory) / 'xnu'
            shutil.copytree(xnu, tree, symlinks=True)
            listed = [Path(x['path']) for x in json.loads(inputs.read_text())['patches']]
            for path in listed:
                subprocess.run(['git', 'apply', str(path)], cwd=tree, check=True)
            for path in (vm, owner, mount, jetsam):
                subprocess.run(['git', 'apply', str(path)], cwd=tree, check=True)
            exec_c = (tree / 'bsd/kern/kern_exec.c').read_text()
            mac_c = (tree / 'security/mac_base.c').read_text()
            assert exec_c.count('amethyst-ios-auth-compat') >= 2  # owner rule + mount block
            assert mac_c.count('amethyst-ios-auth-compat') >= 1
            assert exec_c.count('amethyst-ios-store-compat') >= 4  # both rules + mount block
            assert mac_c.count('amethyst-ios-store-compat') >= 1
            assert exec_c.count('/usr/lib/libunixnu_apple_auth_store.dylib') == 2  # injection rule + mount target
            assert '#include <pexpert/device_tree.h>' in mac_c
            memstatus_c = (tree / 'bsd/kern/kern_memorystatus.c').read_text()
            assert memstatus_c.count('amethyst-jetsam-floor') >= 2  # property lookup + maybe comment
            assert 'amethyst_jetsam_floor_mb' in memstatus_c
        print('PASS: D94 auth patches apply in series order on a patched XNU tree')
    else:
        print('SKIP: no d94-xnu-inputs.json beside the board (pass --xnu with one to apply the series)')
    print('PASS: canonical D94 profile auth patches: self-contained, ordered, /chosen gated, default off')
else:
    print('PASS: canonical D94 profile auth patches: self-contained, ordered, /chosen gated, default off')
    print('SKIP: no XNU tree beside the board (pass --xnu PATH to apply the series)')
