#!/usr/bin/env python3
"""Prepare hash-pinned raw iPhone root images on macOS for policy signing."""
import argparse
import hashlib
import json
import platform
import plistlib
from pathlib import Path
import subprocess
import sys
import re
import time
import tomllib
import urllib.error
from types import SimpleNamespace


# Profile -> (product, build) of its donor IPSW.
PROFILES = {
    'ios-27.0.1-24A446': ('iPhone15,4', '24A446'),
    'ios-27.0.1-24A446-d94ap': ('iPhone17,2', '24A446'),
    'ios-27.2.1-24B156-v54ap': ('iPhone18,2', '24B156'),
}


def connect_ipsw(factory):
    """Retry CDN connection setup only; never retry identity/verification errors."""
    for attempt in range(3):
        try:
            return factory()
        except (urllib.error.URLError, TimeoutError, ConnectionError):
            if attempt == 2:
                raise
            print(f'IPSW connection failed; retry {attempt + 1}/2', flush=True)
            time.sleep(2 ** attempt)


def whole_image_disks(entities, inspect):
    """hdiutil content hints vary; select actual whole read-only image media."""
    disks = []
    for disk in dict.fromkeys(e.get('dev-entry') for e in entities):
        if not disk or not re.fullmatch(r'/dev/disk\d+', disk):
            continue
        info = inspect(disk)
        if (info.get('WholeDisk') is True and not info.get('APFSPhysicalStores') and
                info.get('DeviceNode') == disk and
                info.get('BusProtocol') == 'Disk Image' and info.get('Writable') is False):
            disks.append(disk)
    return disks


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--core', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--profile', default='ios-27.0.1-24A446-d94ap')
    args = parser.parse_args()
    if platform.system() != 'Darwin':
        parser.error('AEA decryption and read-only image attachment require macOS')
    core = args.core.resolve()
    if args.profile not in PROFILES:
        parser.error('Unsupported root-policy profile')
    profile = tomllib.loads((core / 'profiles/os' / args.profile / 'profile.toml').read_text())
    if (profile['ipsw']['product'], profile['ipsw']['build']) != PROFILES[args.profile]:
        parser.error('Root-policy product/build mismatch')
    output = args.output.resolve()
    if output.exists():
        parser.error('Output already exists; choose a new directory')
    output.mkdir(parents=True)
    sys.path.insert(0, str(core / 'scripts'))
    from unixnu.ipsw import Ipsw
    measured = []
    source = connect_ipsw(lambda: Ipsw(SimpleNamespace(board=profile, out_root=output / 'cache'), spec=profile['ipsw']['url']))
    for name, component in (('OS', 'OS'), ('SystemOS', 'Cryptex1,SystemOS')):
        dmg = source.disk_image(component)
        attached = plistlib.loads(subprocess.check_output([
            'hdiutil', 'attach', '-plist', '-nomount', '-readonly', '-noverify', '-noautofsck', str(dmg)]))
        def inspect(disk):
            info = plistlib.loads(subprocess.check_output(['diskutil', 'info', '-plist', disk]))
            fields = ('WholeDisk', 'APFSPhysicalStores', 'DeviceNode', 'BusProtocol', 'Writable', 'MediaReadOnly',
                      'VolumeReadOnly', 'VirtualOrPhysical', 'DiskImage', 'TotalSize',
                      'Content', 'ParentWholeDisk')
            print(json.dumps({'disk': disk, 'properties': {k: info.get(k) for k in fields},
                              'available_keys': sorted(info)}, sort_keys=True), flush=True)
            return info
        print(json.dumps({'attachment_entities': attached['system-entities']}, default=str), flush=True)
        disks = whole_image_disks(attached['system-entities'], inspect)
        if len(disks) != 1:
            # Detach only devices returned by our own image attachment.
            for disk in dict.fromkeys(e.get('dev-entry', '') for e in attached['system-entities']):
                if re.fullmatch(r'/dev/disk\d+', disk):
                    subprocess.run(['hdiutil', 'detach', disk], check=False)
            raise SystemExit(f'{name}: expected one whole virtual disk')
        disk = disks[0]
        partial = output / f'{name}.raw.partial'
        try:
            info = plistlib.loads(subprocess.check_output(['diskutil', 'info', '-plist', disk]))
            if info.get('BusProtocol') != 'Disk Image' or info.get('Writable') is not False:
                raise SystemExit(f'{name}: expected read-only Disk Image media')
            size = info['TotalSize']
            if not isinstance(size, int) or size <= 0:
                raise SystemExit(f'{name}: invalid media size')
            digest = hashlib.sha256()
            with open('/dev/r' + Path(disk).name, 'rb') as stream, partial.open('xb') as target:
                remaining = size
                while remaining:
                    block = stream.read(min(16 << 20, remaining))
                    if not block:
                        raise SystemExit(f'{name}: short raw image read')
                    target.write(block)
                    digest.update(block)
                    remaining -= len(block)
            pinned = profile['root'].get(name.lower() + '_image_sha256')
            if pinned is None:
                # A new profile records its volume UUIDs first: this run measures the digests to pin, and nothing is signed.
                print(f'MEASURED: {name}: {size} bytes, SHA-256 {digest.hexdigest()} (profile has no '
                      f'{name.lower()}_image_sha256 yet)', flush=True)
                measured.append(name)
            elif digest.hexdigest() != pinned:
                raise SystemExit(f'{name}: raw image SHA-256 mismatch: {digest.hexdigest()}')
            partial.rename(output / f'{name}.raw')
            if name not in measured:
                print(f'PASS: {name}: {size} bytes, SHA-256 {digest.hexdigest()}', flush=True)
        finally:
            subprocess.run(['hdiutil', 'detach', disk], check=True)
        # Only remove inputs created inside this invocation's new cache directory.
        dmg.unlink()
        archive = source.cache / Path(source.member(component)).name
        if archive != dmg:
            archive.unlink(missing_ok=True)
    if measured:
        raise SystemExit('Record the measured ' + ' and '.join(measured) + ' SHA-256 in the profile [root] (after checking the '
                         'volume UUIDs), then run again to sign.')


if __name__ == '__main__':
    main()
