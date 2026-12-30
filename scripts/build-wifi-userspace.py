#!/usr/bin/env python3
"""Stage the Wi-Fi supplicant and its launchd job for the GPU add-on (amethyst D94, iOS 27; macOS with Xcode 26).

Port of UniXNU-asteroids' scripts/build-wifi-userspace.py (itself sheng's, UniXNU-sheng 516a780), without its icon-cache job:
drivers/Ath11kWifi's wpa_supplicant 2.12 with the -Dsheng backend (the module's control socket org.unixnu.wifi.control, served by
WifiNet.cpp), signed ad hoc with the no-container entitlement. With --os-launchd the OS's precompiled launchd service dictionary
(/System/Library/xpc/launchd.plist of the D94 24A446 OS image) gets the supplicant's job merged in, every original entry kept, and a
detached ad hoc signature; patches/xnu/native-wifi-supplicant-mounts.patch shows the add-on's xpc/ over /System/Library/xpc and its
wifi-bin/ over /usr/libexec. UNIXNU_WIFI_JOIN names a local file (network name, then its key) staged as wifi-test/join.txt, which the
board joins with wifi-aj=1: test images only, never committed or logged.

    build-wifi-userspace.py OUTPUT [--os-launchd PATH]

OUTPUT gets wifi-bin/, etc/wifi/, daemons/, xpc/ (with --os-launchd), wifi-test/ (with UNIXNU_WIFI_JOIN) and report.json; each top-level
directory is an add-on prefix (scripts/bringup-24A446/addon-trustcache.py adddir). CI: ios27-kernel.yml with wifi_userspace=true.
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

LABEL = 'org.unixnu.wifi.supplicant'


def supplicant_job():
    """The supplicant's launchd job: the add-on's daemons/ entry and the job merged into the launchd cache."""
    # -s: warnings and errors go to syslog; no log file grows on Data.
    return {'Label': LABEL, 'ProgramArguments': [
        '/usr/libexec/unixnu-wpa_supplicant', '-Dsheng', '-ien0', '-c/private/var/ngpu/etc/wifi/wpa_supplicant.conf', '-q', '-s'],
        'RunAtLoad': True, 'KeepAlive': True, 'ThrottleInterval': 3, 'UserName': 'root', 'Umask': 0o77, 'ProcessType': 'Interactive'}


def cdhash(path, detached=None):
    command = ['codesign', '--display', '--verbose=4'] + (['--detached', str(detached)] if detached else []) + [str(path)]
    detail = subprocess.run(command, check=True, capture_output=True, text=True).stderr
    match = re.search(r'^CDHash=([0-9a-f]{40})$', detail, re.M)
    if not match:
        raise SystemExit(f'no CDHash for {path}')
    return match[1]


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('output', type=Path)
    parser.add_argument('--os-launchd', type=Path, help="the OS image's /System/Library/xpc/launchd.plist")
    args = parser.parse_args()
    root = Path(__file__).resolve().parents[1]
    component = root / 'drivers/Ath11kWifi'
    out = args.output.resolve()
    shutil.rmtree(out, ignore_errors=True)
    for name in ('wifi-bin', 'etc/wifi', 'daemons'):
        (out / name).mkdir(parents=True)

    subprocess.run([sys.executable, component / 'tools/build-supplicant.py', '--target', 'ios'], check=True)
    binary = out / 'wifi-bin/unixnu-wpa_supplicant'
    shutil.copy2(component / 'out/wpa-ios/bin/wpa_supplicant', binary)
    binary.chmod(0o755)
    entitlements = out.parent / 'wifi-entitlements.plist'
    entitlements.write_bytes(plistlib.dumps({'com.apple.private.security.no-container': True}))   # else iOS containerizes it
    subprocess.run(['codesign', '--force', '--sign', '-', '--pagesize', '4096', '--identifier', LABEL,
                    '--entitlements', entitlements, binary], check=True)
    subprocess.run(['codesign', '--verify', '--strict', binary], check=True)
    supplicant_cdhash = cdhash(binary)

    (out / 'etc/wifi/wpa_supplicant.conf').write_text('# Networks arrive from the native Wi-Fi control channel.\nap_scan=1\n')
    # -s: warnings and errors go to syslog; no log file grows on Data.
    job = supplicant_job()
    (out / f'daemons/{LABEL}.plist').write_bytes(plistlib.dumps(job))

    report = {'built': True, 'target': 'ios27', 'supplicant_cdhash': supplicant_cdhash, 'hardware_verified': False,
              'join_test': bool(os.environ.get('UNIXNU_WIFI_JOIN'))}
    if os.environ.get('UNIXNU_WIFI_JOIN'):
        (out / 'wifi-test').mkdir()
        (out / 'wifi-test/join.txt').write_bytes(Path(os.environ['UNIXNU_WIFI_JOIN']).read_bytes())

    if args.os_launchd:
        # UniXNU scripts/build-boot-runtime.py merge_launchd_cache and sign_launchd_cache.
        source = args.os_launchd.read_bytes()
        original, merged = plistlib.loads(source), plistlib.loads(source)
        jobs = merged['LaunchDaemons']
        key = f'/System/Library/LaunchDaemons/{LABEL}.plist'
        if key in jobs:
            raise SystemExit('the OS launchd cache already owns ' + key)
        jobs[key] = job
        assert all(merged[k] == v for k, v in original.items() if k != 'LaunchDaemons')
        assert all(jobs[k] == v for k, v in original['LaunchDaemons'].items())
        cache = out / 'xpc/launchd.plist'
        cache.parent.mkdir()
        # launchd's private cached-plist parser: Apple's own binary serializer, not Python's.
        cache.write_bytes(plistlib.dumps(merged, fmt=plistlib.FMT_XML, sort_keys=False))
        subprocess.run(['plutil', '-convert', 'binary1', cache], check=True)
        assert plistlib.loads(cache.read_bytes()) == merged
        signature = cache.with_suffix('.plist.sig')
        subprocess.run(['codesign', '--force', '--sign', '-', '--pagesize', '4096', '--digest-algorithm', 'sha256',
                        '--identifier', 'org.unixnu.wifi.launchd-cache', '--detached', signature, cache], check=True)
        report['launchd_cache'] = dict(source_sha256=hashlib.sha256(source).hexdigest(),
                                       output_sha256=hashlib.sha256(cache.read_bytes()).hexdigest(),
                                       original_jobs=len(original['LaunchDaemons']), added_job=key,
                                       cdhash=cdhash(cache, signature))

    files = sorted(p for p in out.rglob('*') if p.is_file() and p.name != 'report.json' and 'wifi-test' not in p.parts)
    report['files'] = {str(p.relative_to(out)): hashlib.sha256(p.read_bytes()).hexdigest() for p in files}
    report['supplicant'] = json.loads((component / 'out/wpa-ios/report.json').read_text())
    (out / 'report.json').write_text(json.dumps(report, indent=2) + '\n')
    print(json.dumps({k: v for k, v in report.items() if k != 'supplicant'}, indent=2))


if __name__ == '__main__':
    main()
