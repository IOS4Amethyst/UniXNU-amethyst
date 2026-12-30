#!/usr/bin/env python3
"""Stage AppleAuthStore's userspace for the D94 (amethyst) GPU add-on: macOS with Xcode 26.

Port of UniXNU/UniXNU-fuxi's scripts/build-fuxi-runtime.py build_apple_auth_store(), adapted to
this board's conventions and the /chosen switches in the D94 OS profile's patches:

  owner-compat-inject.patch        amethyst-ios-auth-compat=1  -> Apple ID / iCloud / APNs daemons
                                   amethyst-ios-store-compat=1 -> App Store / installd / passd daemons
                                   each gets DYLD_INSERT_LIBRARIES=/usr/lib/libunixnu_apple_auth_store.dylib
                                   and __mac_syscall('AMFI', 90) kAmfiDyldInsertFlags (0xbf) only for the rule's own csid
  ios-auth-compat-addon-mount.patch  mounts (per-file checked, union, read-only, still needs
                                   gpu-addon=1) the add-on's lib/ over /usr/lib and bin/ over /usr/libexec

The add-on (scripts/bringup-24A446/addon-trustcache.py adddir / unixnu's addon-add-dir.py) gets:
  lib/libunixnu_apple_auth_store.dylib        compat/AppleAuthStoreCompat.mm (DYLD_INTERPOSE)
  bin/unixnu-anisetted                        anisetted/ (127.0.0.1:6969: ADI, Store AMD/MD, KBSYNC, fpdec)
  bin/unixnu-sapd, bin/unixnu-fp-engines/*    optional (UNIXNU_ENABLE_SAPD=1, fuxi's default)
The anisetted and sapd LaunchDaemon plists are owner daemons merged into the OS /System/Library/xpc/launchd.plist
(--os-launchd) exactly like build-wifi-userspace.py: every original entry kept, binary1, detached sha256 signature
with the 16 KiB page size (fuxi's org.unixnu.fuxi.launchd-cache id is used for the same cache), and the detached
signature's CDHash goes into the boot trust cache with addon-trustcache.py trusthash.

Builds with the upstream scripts unchanged (--target arm64e-apple-ios27.0 --pagesize 16384):
  scripts/build-compat.py      -> lib/libunixnu_apple_auth_store.dylib
  scripts/build-anisetted.py   -> bin/unixnu-anisetted (--cache-dir <output>/.cache/apple-auth-deps --sign)
  sapd/scripts/build-sapd.py   -> bin/unixnu-sapd (optional; Unicorn, strict W^X)

    build-amethyst-auth-userspace.py OUTPUT [--os-launchd PATH] [--with-wifi-daemon] [--apple-auth-store DIR] [--no-sapd]

--with-wifi-daemon also merges build-wifi-userspace.py's org.unixnu.wifi.supplicant job into the cache: the add-on xpc/ is
one file and replaces the Wi-Fi userspace cache, so a cache built here alone would drop the supplicant.

OUTPUT gets lib/, bin/, daemons/, xpc/ (with --os-launchd), auth-state/ (the anisetted state dir seed) and
report.json. No iPhoneOS SDK, no phone: run this on a macOS runner (.github/workflows/ios27-auth-userspace.yml).
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import plistlib
import re
import shutil
import subprocess
import sys

LABEL_ANISETTED = 'org.unixnu.anisetted'
LABEL_SAPD = 'org.unixnu.sapd'
CACHE_ID = 'org.unixnu.amethyst.launchd-cache'
PAGESIZE = 16384
TARGET = 'arm64e-apple-ios27.0'


def run(*command, **kwargs):
    print('+', ' '.join(str(c) for c in command))
    return subprocess.run([str(c) for c in command], check=True, **kwargs)


def cdhash(path, detached=None):
    command = ['codesign', '--display', '--verbose=4'] + (['--detached', str(detached)] if detached else []) + [str(path)]
    detail = subprocess.run(command, check=True, capture_output=True, text=True).stderr
    match = re.search(r'^CDHash=([0-9a-f]{40})$', detail, re.M)
    if not match:
        raise SystemExit(f'no CDHash for {path}')
    return match[1]


def _supplicant_job():
    """build-wifi-userspace.py's supplicant job dict (the file name has a hyphen: load it by path)."""
    import importlib.util
    path = Path(__file__).resolve().parent / 'build-wifi-userspace.py'
    spec = importlib.util.spec_from_file_location('build_wifi_userspace', path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module.supplicant_job()


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('output', type=Path)
    parser.add_argument('--os-launchd', type=Path, help="the OS image's /System/Library/xpc/launchd.plist")
    parser.add_argument('--apple-auth-store', type=Path, default=None,
                        help='UniXNU/AppleAuthStore checkout (default: drivers/AppleAuthStore submodule)')
    parser.add_argument('--no-sapd', action='store_true', help='skip unixnu-sapd (Unicorn) as fuxi can')
    parser.add_argument('--with-wifi-daemon', action='store_true',
                        help='also merge the Wi-Fi supplicant job (build-wifi-userspace.py) into the launchd cache: the add-on '
                             'xpc/ replaces the Wi-Fi userspace cache, so one cache has to carry both jobs')
    args = parser.parse_args()

    root = Path(__file__).resolve().parents[1]
    auth = (args.apple_auth_store or (root / 'drivers/AppleAuthStore')).resolve()
    if not (auth / 'scripts/build-compat.py').is_file():
        raise SystemExit(f'Missing AppleAuthStore checkout at {auth}; '
                         'git submodule update --init drivers/AppleAuthStore')
    out = args.output.resolve()
    shutil.rmtree(out, ignore_errors=True)
    for name in ('lib', 'bin', 'daemons'):
        (out / name).mkdir(parents=True)

    # 1. Compatibility dylib (/usr/lib/libunixnu_apple_auth_store.dylib, DYLD_INTERPOSE + ObjC++, ad hoc signed).
    compat_out = out / 'compat-build'
    run(sys.executable, auth / 'scripts/build-compat.py', '--output', compat_out,
        '--target', TARGET, '--pagesize', PAGESIZE)
    dylib = out / 'lib/libunixnu_apple_auth_store.dylib'
    shutil.copy2(compat_out / 'lib/libunixnu_apple_auth_store.dylib', dylib)
    run('codesign', '--verify', '--strict', dylib)
    compat_report = json.loads((compat_out / 'report.json').read_text())
    shutil.rmtree(compat_out)

    # 2. anisetted (apple-auth v0.1.3 + mbedtls, 127.0.0.1:6969), signed with anisetted/entitlements.plist.
    deps_cache = out / '.cache/apple-auth-deps'
    anisetted = out / 'bin/unixnu-anisetted'
    run(sys.executable, auth / 'scripts/build-anisetted.py', '--cache-dir', deps_cache,
        '--output', anisetted, '--target', TARGET, '--pagesize', PAGESIZE, '--sign')
    run('codesign', '--verify', '--strict', anisetted)
    shutil.copy2(auth / 'anisetted/org.unixnu.anisetted.plist', out / f'daemons/{LABEL_ANISETTED}.plist')

    # 3. Optional sapd (NAC/Mescal signing, 127.0.0.1:8099, Unicorn) and the FairPlay engine libs fuxi fetches.
    binaries = ['unixnu-anisetted']
    if not args.no_sapd and os.environ.get('UNIXNU_ENABLE_SAPD', '1') == '1':
        sapd = out / 'bin/unixnu-sapd'
        engines = out / 'bin/unixnu-fp-engines'
        engines.mkdir(parents=True, exist_ok=True)
        run(sys.executable, auth / 'sapd/scripts/build-sapd.py', '--cache-dir', deps_cache / 'unicorn-ios',
            '--output', sapd, '--pagesize', PAGESIZE, '--sign')
        run('codesign', '--verify', '--strict', sapd)
        run(sys.executable, auth / 'sapd/scripts/fetch-fp-engines.py', '--cache-dir', deps_cache / 'fp-engines',
            '--output', engines)
        run(sys.executable, auth / 'sapd/scripts/fetch-aoskit.py', '--cache-dir', deps_cache / 'aoskit',
            '--output', engines)
        shutil.copy2(auth / 'sapd/org.unixnu.sapd.plist', out / f'daemons/{LABEL_SAPD}.plist')
        binaries.append('unixnu-sapd')
    shutil.rmtree(deps_cache, ignore_errors=True)

    # 4. anisetted's state dir (/private/var/db/unixnu-auth/adi) and the loopback switch for the compat
    #    dylib: anisetted serves 127.0.0.1:6969; the dylib defaults to that URL when anisette_url.txt is
    #    missing, so no file is staged in the add-on (the kernel does not mount the add-on over /private/var/db).
    (out / 'auth-state/adi').mkdir(parents=True)

    report = {
        'built': True, 'target': TARGET, 'pagesize': PAGESIZE, 'hardware_verified': False,
        'apple_auth_store': {'commit': subprocess.run(['git', '-C', str(auth), 'rev-parse', 'HEAD'],
                                                       capture_output=True, text=True).stdout.strip()},
        'compat': compat_report,
        'binaries': binaries,
        'dylib_cdhash': cdhash(dylib),
        'anisetted_cdhash': cdhash(anisetted),
    }

    if args.os_launchd:
        # Merge the owner daemons into the OS launchd cache exactly as build-wifi-userspace.py does:
        # every original entry kept, Apple's binary1 serialisation, detached sha256 signature 16 KiB.
        source = args.os_launchd.read_bytes()
        original, merged = plistlib.loads(source), plistlib.loads(source)
        jobs = merged['LaunchDaemons']
        added = []
        for plist in sorted((out / 'daemons').glob('*.plist')):
            job = plistlib.loads(plist.read_bytes())
            key = f'/System/Library/LaunchDaemons/{plist.name}'
            if key in jobs:
                raise SystemExit('the OS launchd cache already owns ' + key)
            jobs[key] = job
            added.append(key)
        if args.with_wifi_daemon:
            # The add-on xpc/ is one file: it replaces the Wi-Fi userspace cache (OS + org.unixnu.wifi.supplicant), so this
            # merge has to carry that job too or the supplicant disappears (the job is build-wifi-userspace.py's own).
            wifi = _supplicant_job()
            key = f'/System/Library/LaunchDaemons/{wifi["Label"]}.plist'
            assert key not in jobs, 'the OS launchd cache already owns ' + key
            jobs[key] = wifi
            added.append(key)
        assert added, 'no daemons to merge'
        assert all(merged[k] == v for k, v in original.items() if k != 'LaunchDaemons')
        assert all(jobs[k] == v for k, v in original['LaunchDaemons'].items())
        cache = out / 'xpc/launchd.plist'
        cache.parent.mkdir()
        cache.write_bytes(plistlib.dumps(merged, fmt=plistlib.FMT_XML, sort_keys=False))
        run('plutil', '-convert', 'binary1', cache)
        assert plistlib.loads(cache.read_bytes()) == merged
        signature = cache.with_suffix('.plist.sig')
        run('codesign', '--force', '--sign', '-', '--pagesize', str(PAGESIZE), '--digest-algorithm', 'sha256',
            '--identifier', CACHE_ID, '--detached', signature, cache)
        report['launchd_cache'] = dict(source_sha256=hashlib.sha256(source).hexdigest(),
                                       output_sha256=hashlib.sha256(cache.read_bytes()).hexdigest(),
                                       original_jobs=len(original['LaunchDaemons']), added_jobs=added,
                                       cdhash=cdhash(cache, signature))

    files = sorted(p for p in out.rglob('*') if p.is_file() and p.name != 'report.json' and '.cache' not in p.parts)
    report['files'] = {str(p.relative_to(out)): hashlib.sha256(p.read_bytes()).hexdigest() for p in files}
    (out / 'report.json').write_text(json.dumps(report, indent=2) + '\n')
    print(json.dumps({k: v for k, v in report.items() if k != 'compat'}, indent=2))


if __name__ == '__main__':
    main()
