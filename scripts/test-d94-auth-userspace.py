#!/usr/bin/env python3
"""Offline check: the amethyst AppleAuthStore staging agrees with the D94 kernel switches.

Host only, no macOS build: the script itself only runs on a macOS runner (Xcode), but what it stages, where
it lands, and the /chosen switches that turn it on can be checked here against the OS-profile patches:

  owner-compat-inject.patch        amethyst-ios-auth-compat / amethyst-ios-store-compat (u32, /chosen)
                                   -> DYLD_INSERT_LIBRARIES=/usr/lib/libunixnu_apple_auth_store.dylib
  ios-auth-compat-addon-mount.patch  /private/var/ngpu/lib/libunixnu_apple_auth_store.dylib -> /usr/lib
                                     /private/var/ngpu/bin/unixnu-anisetted -> /usr/libexec

and the staging script (scripts/build-amethyst-auth-userspace.py) copies the same file names into the add-on
prefixes lib/ (-> /private/var/ngpu/lib) and bin/ (-> /private/var/ngpu/bin), the anisetted LaunchDaemon label
is org.unixnu.anisetted, and its plist's ProgramArguments point at /usr/libexec/unixnu-anisetted.
"""
from pathlib import Path
import re

ROOT = Path(__file__).resolve().parents[1]
PROFILE = ROOT / 'profiles/os/ios-27.0.1-24A446-d94ap'
PATCHES = PROFILE / 'patches/xnu-12377'
SCRIPT = ROOT / 'scripts/build-amethyst-auth-userspace.py'
SUBMODULE = ROOT / 'drivers/AppleAuthStore'
WORKFLOW = ROOT / '.github/workflows/ios27-auth-userspace.yml'
DYLIB = 'libunixnu_apple_auth_store.dylib'
ANISETTED = 'unixnu-anisetted'

def load_script(name):
    """Load a build script module by file name (the names have hyphens)."""
    import importlib.util
    spec = importlib.util.spec_from_file_location(name.replace('-', '_').replace('.', '_'), ROOT / 'scripts' / name)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


script = SCRIPT.read_text()
owner = (PATCHES / 'owner-compat-inject.patch').read_text()
mount = (PATCHES / 'ios-auth-compat-addon-mount.patch').read_text()

# 1. The staging script exists, is executable and builds through the upstream AppleAuthStore cache.
assert SCRIPT.is_file() and SCRIPT.stat().st_mode & 0o111, 'staging script not executable'
for needle in ("auth / 'scripts/build-compat.py'", "auth / 'scripts/build-anisetted.py'",
               "auth / 'sapd/scripts/build-sapd.py'", "auth / 'anisetted/org.unixnu.anisetted.plist'",
               "auth / 'sapd/org.unixnu.sapd.plist'", "auth / 'sapd/scripts/fetch-fp-engines.py'",
               "auth / 'sapd/scripts/fetch-aoskit.py'"):
    assert needle in script, needle
assert "TARGET = 'arm64e-apple-ios27.0'" in script
assert 'PAGESIZE = 16384' in script
assert "'--target', TARGET, '--pagesize', PAGESIZE" in script
assert "CACHE_ID = 'org.unixnu.amethyst.launchd-cache'" in script
assert "'--digest-algorithm', 'sha256'" in script and "'--detached', signature" in script

# 2. Staged names and prefixes match the mount patch's per-file checks.
assert f"lib/{DYLIB}" in script, 'dylib not staged under lib/'
assert f"bin/{ANISETTED}" in script, 'anisetted not staged under bin/'
assert f'/private/var/ngpu/lib/{DYLIB}' in mount
assert f'/private/var/ngpu/bin/{ANISETTED}' in mount
assert f'/usr/lib/{DYLIB}' in owner, 'injection rule does not use the staged dylib'
assert f'/{DYLIB}' not in owner.replace(f'/usr/lib/{DYLIB}', ''), 'old dylib name left in the rule'

# 3. Switch names and gate: the staging is default off, the kernel reads /chosen u32s.
assert 'amethyst-ios-auth-compat' in owner and 'amethyst-ios-store-compat' in owner
assert 'amethyst-ios-auth-compat' in mount and 'amethyst-ios-store-compat' in mount
assert 'int v = 0;' in owner or 'uint32_t u = 0;' in owner

# 4. Daemon plists: label and ProgramArguments match where the mount puts the binaries.
assert "LABEL_ANISETTED = 'org.unixnu.anisetted'" in script
assert "LABEL_SAPD = 'org.unixnu.sapd'" in script
if SUBMODULE.is_dir():
    plist = (SUBMODULE / 'anisetted/org.unixnu.anisetted.plist').read_text()
    assert '<string>org.unixnu.anisetted</string>' in plist
    assert f'<string>/usr/libexec/{ANISETTED}</string>' in plist, 'plist ProgramArguments point elsewhere'
    sapd = (SUBMODULE / 'sapd/org.unixnu.sapd.plist').read_text()
    assert '<string>org.unixnu.sapd</string>' in sapd
    assert '<string>/usr/libexec/unixnu-sapd</string>' in sapd
else:
    print('SKIP: drivers/AppleAuthStore submodule not checked out; plist assertions skipped')

# 5. The workflow builds the same script and stages the merged, signed launchd cache from the OS image.
wf = WORKFLOW.read_text()
assert 'build-amethyst-auth-userspace.py' in wf
assert 'launchd_cache' in wf
assert 'org.unixnu.anisetted.plist' in wf
assert 'submodule update --init --recursive drivers/AppleAuthStore' in wf
assert 'arm64e-apple-ios27.0' in wf
# The add-on xpc/ is one file: replacing the Wi-Fi userspace cache has to keep the supplicant job.
assert '--with-wifi-daemon' in wf and '--with-wifi-daemon' in script
assert 'def supplicant_job' in (ROOT / 'scripts/build-wifi-userspace.py').read_text()
wifi_job = load_script('build-wifi-userspace.py').supplicant_job()
assert wifi_job['Label'] == 'org.unixnu.wifi.supplicant'
assert wifi_job['ProgramArguments'][0] == '/usr/libexec/unixnu-wpa_supplicant'
assert load_script('build-amethyst-auth-userspace.py')._supplicant_job() == wifi_job

# 6. The Unicorn fixes for a macOS runner (Xcode 26.6's Apple clang predefines __int128_t; a macOS
#    runner has no pkg-config): device-repo patches, applied to the submodule checkout by the
#    workflow before the build, because UniXNU/AppleAuthStore is read only for us (pin 6721554).
#    They edit sapd/scripts/build-sapd.py's replace_once list and the --self-test-patch copies;
#    they are checked against the pin's own file, not the working tree (which may already have
#    the patches applied). The pkg-config patch is a second layer: its context is the
#    int128-patched file.
PATCHES = [ROOT / 'patches/AppleAuthStore/unicorn-int128-typedef.patch',
           ROOT / 'patches/AppleAuthStore/unicorn-pkg-config-probe.patch']
for patch_path in PATCHES:
    assert patch_path.is_file(), patch_path
    assert patch_path.stem in wf, f'workflow does not apply {patch_path.name}'
assert 'for p in unicorn-int128-typedef unicorn-pkg-config-probe; do' in wf, 'workflow patch loop missing'
assert wf.count('git -C drivers/AppleAuthStore apply') == 2, 'expected --check + apply in the workflow'
int128_patch = PATCHES[0].read_text()
assert 'defined(__SIZEOF_INT128__)' in int128_patch, 'int128 guard missing'
assert 'int128.h __int128_t typedef' in int128_patch, 'replace_once label missing'
assert "'int128.h'" in int128_patch, 'self-test int128.h copy missing'
pkg_patch = PATCHES[1].read_text()
assert 'qemu/configure pkg-config probe' in pkg_patch, 'pkg-config replace_once label missing'
assert "'configure'" in pkg_patch, 'self-test configure copy missing'
assert 'pkg-config binary' in pkg_patch and 'error_exit' in pkg_patch, 'pkg-config error_exit anchor missing'
if SUBMODULE.is_dir():
    import subprocess
    pin = subprocess.run(['git', '-C', str(SUBMODULE), 'show', 'HEAD:sapd/scripts/build-sapd.py'],
                         capture_output=True, text=True)
    if pin.returncode == 0:
        # every hunk's removed lines must be in the file the patch is anchored to: the pin for
        # the int128 patch, the int128-patched text for the pkg-config patch (pure additions).
        lines = pin.stdout.splitlines()
        for patch_text, markers in ((int128_patch, ('int128.h __int128_t typedef', 'defined(__SIZEOF_INT128__)')),
                                    (pkg_patch, ('qemu/configure pkg-config probe', 'WARNING: pkg-config binary'))):
            removed = [line[1:] for line in patch_text.splitlines()
                       if line.startswith('-') and not line.startswith('---')]
            assert all(r in lines for r in removed), f'{patch_text.splitlines()[1]} does not match the pinned build-sapd.py'
            added = [line[1:] for line in patch_text.splitlines()
                     if line.startswith('+') and not line.startswith('+++')]
            for marker in markers:
                assert any(marker in line for line in added), f'{marker} missing from the patch'
                assert not any(marker in line for line in lines), f'{marker} already in the pin'
            lines = lines + added  # stack the next patch on top
    else:
        print('SKIP: drivers/AppleAuthStore submodule not checked out; Unicorn patch apply check skipped')

print('PASS: D94 AppleAuthStore staging agrees with the kernel switches and mount names')
