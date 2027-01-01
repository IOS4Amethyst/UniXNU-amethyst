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
assert 'for p in unicorn-int128-typedef unicorn-pkg-config-probe compat-absinthe-sapd; do' in wf, \
    'workflow patch loop missing'
assert wf.count('git -C drivers/AppleAuthStore apply') == 2, 'expected --check + apply in the workflow'
# The compat patch is the third one: the Absinthe-header routing through unixnu-sapd (kaud175 sent
# no X-MMe-Nas-E at all -> HTTP 400). It is applied after the Unicorn ones to the same checkout.
compat_patch = ROOT / 'patches/AppleAuthStore/compat-absinthe-sapd.patch'
assert compat_patch.is_file(), compat_patch
assert compat_patch.stem in wf, f'workflow does not apply {compat_patch.name}'
compat_text = compat_patch.read_text()
assert 'rw_aa_absinthe_sapd_headers' in compat_text, 'compat patch: sapd header builder missing'
assert 'X-MMe-Nas-Qualify' in compat_text and 'X-MMe-Nas-E' in compat_text, 'compat patch: headers missing'
assert 'unixnu_sapd_absinthe_sign' in compat_text, 'compat patch: sapd signer route missing'
# kaud184: the lazy NAC engine start (~3.6 s handshake) raced the first sign-in (nas=0 nas_e=0 ->
# HTTP 400 reason=3005); sapd prewarms it at start and the compat signer retries the POST.
assert 'void prewarm()' in compat_text, 'compat patch: sapd prewarm missing'
assert 'g_nac.prewarm();' in compat_text, 'compat patch: sapd prewarm call missing'
assert 'fuxi-sapd[nac]: prewarm %s (engine=%d nac_ctx=%d)' in compat_text, 'compat patch: prewarm log missing'
assert 'sapd absinthe sign retry %d' in compat_text, 'compat patch: sign retry log missing'
assert 'const int kTries = 4;' in compat_text, 'compat patch: sign retry loop missing'
# state.json per device: anisetted writes it as soon as it drew a new identity (it used to be
# written only on a successful GSA / Store provisioning, so a phone that never got one kept
# nothing), and sapd no longer falls back to the shared fuxi_nac_identity_default() identity
# when state.json is missing - it seeds one (arc4random, anisetted's file shape) and keeps it.
assert 'ensure_state_seed()' in compat_text, 'compat patch: sapd state.json seed missing'
assert 'state.json missing and could not be seeded' in compat_text, 'compat patch: sapd seed fallback log missing'
assert 'unixnu-anisetted: state.json write failed' in compat_text, 'compat patch: anisetted state.json write log missing'
assert 'g_state.ensure_identity_locked();' in compat_text, 'compat patch: anisetted start identity missing'
assert '-	if (proc == NULL || strcmp(proc, "ind") != 0) {' in compat_text, 'compat patch: ind gate change missing'
assert '+	if (proc == NULL || !rw_proc_wants_nac_signer_hooks(proc)) {' in compat_text, \
    'compat patch: signer gate change missing'
assert 'diff --git a/compat/AppleAuthStoreCompat.mm b/compat/AppleAuthStoreCompat.mm' in compat_text
assert 'AAAbsintheHeaders' in compat_text, 'compat patch: diag tag missing'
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
    # The compat patch is anchored to the pin's compat/AppleAuthStoreCompat.mm: every removed line
    # must be in that file, and the added lines must not be (it is applied to a clean checkout).
    compat_pin = subprocess.run(['git', '-C', str(SUBMODULE), 'show', 'HEAD:compat/AppleAuthStoreCompat.mm'],
                                capture_output=True, text=True)
    if compat_pin.returncode == 0:
        clines = compat_pin.stdout.splitlines()
        # The patch now also carries anisetted/sapd hunks; anchor only the compat file's section.
        compat_section = compat_text.split('diff --git a/compat/AppleAuthStoreCompat.mm b/compat/AppleAuthStoreCompat.mm', 1)[1]
        compat_section = compat_section.split('\ndiff --git ', 1)[0]
        removed = [line[1:] for line in compat_section.splitlines()
                   if line.startswith('-') and not line.startswith('---')]
        assert removed, 'compat patch has no removed lines'
        assert all(r in clines for r in removed), 'compat-absinthe-sapd.patch does not match the pinned AppleAuthStoreCompat.mm'
        for marker in ('rw_aa_absinthe_sapd_headers(', 'AAURLSessionContext Absinthe via sapd'):
            assert not any(marker in line for line in clines), f'{marker} already in the pin'
        # the anisetted and sapd sections are anchored to their pin files the same way
        for rel, markers in (('anisetted/unixnu_anisetted.mm', ('state.json write failed', 'g_state.ensure_identity_locked();')),
                             ('sapd/unixnu_sapd.mm', ('ensure_state_seed()', 'state.json missing and could not be seeded'))):
            section = compat_text.split(f'diff --git a/{rel} b/{rel}', 1)[1].split('\ndiff --git ', 1)[0]
            pin_file = subprocess.run(['git', '-C', str(SUBMODULE), 'show', f'HEAD:{rel}'],
                                      capture_output=True, text=True)
            assert pin_file.returncode == 0, rel
            plines = pin_file.stdout.splitlines()
            removed = [line[1:] for line in section.splitlines()
                       if line.startswith('-') and not line.startswith('---')]
            assert removed, f'{rel}: no removed lines'
            assert all(r in plines for r in removed), f'compat-absinthe-sapd.patch does not match the pinned {rel}'
            for marker in markers:
                assert not any(marker in line for line in plines), f'{marker} already in the pin'
    else:
        print('SKIP: drivers/AppleAuthStore submodule not checked out; compat patch apply check skipped')
else:
    print('SKIP: drivers/AppleAuthStore submodule not checked out; compat patch anchor check skipped')

print('PASS: D94 AppleAuthStore staging agrees with the kernel switches and mount names')
