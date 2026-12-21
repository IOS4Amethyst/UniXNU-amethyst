#!/usr/bin/env python3
"""Page-size checks for the 16 KiB CPU + 4 KiB SMMU hybrid (https://unixnu.com/porting/page-tables).

  defconfigs  Every configs/*_16k_defconfig matches its 4K partner (the same name without _16k)
              line for line apart from CONFIG_XNU_ARM64_16K_PAGES and CONFIG_XNU_NATIVE_CS_HASH_CACHE,
              and [package.defconfig] in board.toml only names defconfigs that exist. With --core,
              no arm64 OS profile is mapped to a 16K defconfig.
  core        Before a build: a 16K defconfig needs a core that carries the 16K option
              (arm64-bcm2837-16k-option.patch in the arm64e series and the page-size switch in
              scripts/unixnu) and, with --os, an arm64e OS profile.
  kernel      After a build: with a 16K defconfig, the XNU compile records that the board's
              archive builders copy their flags from (osfmk startup, bsd bsd_init, iokit
              IOPlatformExpert) carry -DXNU_ARM64_16K_PAGES=1; with a 4K defconfig no record does.
              Other records without the flag are listed as a warning (a stale tree shows here).

Nothing is built or changed; each command exits 1 with the reasons when a check fails.
"""
import argparse
import re
import sys
import tomllib
from pathlib import Path

DEVICE = Path(__file__).resolve().parents[1]
PAGE_KEYS = ('XNU_ARM64_16K_PAGES', 'XNU_NATIVE_CS_HASH_CACHE')
CORE_PATCH = 'arm64-bcm2837-16k-option.patch'
FLAG = '-DXNU_ARM64_16K_PAGES=1'
# Compile records spell it as one argument or as '-D', 'XNU_ARM64_16K_PAGES=1'.
FLAG_RE = re.compile(r'"-D(?:",\s*")?XNU_ARM64_16K_PAGES=1"')
# The records the archive builders (build-amethyst-*.py, build-arm-driver.py, ...) copy flags from.
KEY_RECORDS = (('osfmk', 'startup.o.json'), ('bsd', 'bsd_init.o.json'), ('iokit', 'IOPlatformExpert.cpo.json'))


def parse(path):
    """CONFIG_* values of a defconfig, with '# CONFIG_X is not set' read as n."""
    values = {}
    for number, line in enumerate(path.read_text().splitlines(), 1):
        line = line.strip()
        unset = re.fullmatch(r'# CONFIG_(\w+) is not set', line)
        if unset:
            name, value = unset.group(1), 'n'
        elif not line or line.startswith('#'):
            continue
        else:
            match = re.fullmatch(r'CONFIG_(\w+)=(.*)', line)
            if not match:
                raise SystemExit(f'{path.name}:{number}: not CONFIG_NAME=value: {line}')
            name, value = match.groups()
        if name in values:
            raise SystemExit(f'{path.name}:{number}: CONFIG_{name} is set twice')
        values[name] = value
    return values


def is_16k(values):
    return values.get('XNU_ARM64_16K_PAGES') == 'y'


def profile_arch(name, device, core):
    for root in (device, core):
        if root is None:
            continue
        path = root / 'profiles/os' / name / 'profile.toml'
        if path.is_file():
            # The core's profile loader reads a missing arch as arm64 (iPadOS 17 has none).
            return tomllib.loads(path.read_text()).get('os', {}).get('arch', 'arm64')
    return None


def check_defconfigs(a):
    errors = []
    configs = a.device / 'configs'
    pairs = sorted(configs.glob('*_16k_defconfig'))
    if not pairs:
        errors.append('no *_16k_defconfig in configs/')
    for path16 in pairs:
        path4 = configs / path16.name.replace('_16k_defconfig', '_defconfig')
        if not path4.is_file():
            errors.append(f'{path16.name}: no 4K partner {path4.name}')
            continue
        v16, v4 = parse(path16), parse(path4)
        before = len(errors)
        if (v16.get('XNU_ARM64_16K_PAGES'), v16.get('XNU_NATIVE_CS_HASH_CACHE')) != ('y', 'n'):
            errors.append(f'{path16.name}: needs CONFIG_XNU_ARM64_16K_PAGES=y and CONFIG_XNU_NATIVE_CS_HASH_CACHE=n')
        if (v4.get('XNU_ARM64_16K_PAGES'), v4.get('XNU_NATIVE_CS_HASH_CACHE')) != ('n', 'y'):
            errors.append(f'{path4.name}: needs 16K pages unset and CONFIG_XNU_NATIVE_CS_HASH_CACHE=y')
        for key in sorted((set(v16) | set(v4)) - set(PAGE_KEYS)):
            if v16.get(key) != v4.get(key):
                errors.append(f'{path16.name}: CONFIG_{key}={v16.get(key)} but {path4.name} has {v4.get(key)}')
        if len(errors) == before:
            print(f'{path16.name} / {path4.name}: {len(v16)} options, only the page lines differ')
    board = tomllib.loads((a.device / 'board.toml').read_text())
    mapping = board.get('package', {}).get('defconfig', {})
    for os_name, name in mapping.items():
        path = configs / name
        if not path.is_file():
            errors.append(f'board.toml [package.defconfig] {os_name}: {name} does not exist')
            continue
        arch = profile_arch(os_name, a.device, a.core)
        if a.core and arch is None:
            errors.append(f'board.toml [package.defconfig] {os_name}: no OS profile in the device or core')
        elif arch == 'arm64' and is_16k(parse(path)):
            errors.append(f'board.toml [package.defconfig] {os_name} ({arch}): {name} selects 16K pages, '
                          'which only the arm64e series supports')
        print(f'{os_name} ({arch or "arch not checked"}): {name}, '
              f'{"16K" if is_16k(parse(path)) else "4K"} pages')
    return errors


def check_core(a):
    errors = []
    path = a.device / 'configs' / a.defconfig
    if not path.is_file():
        return [f'{a.defconfig} does not exist']
    if not is_16k(parse(path)):
        print(f'{a.defconfig}: 4K pages, no core requirement')
        return errors
    series = a.core / 'profiles/arch/arm64e/patches/xnu/series'
    if not series.is_file() or CORE_PATCH not in series.read_text():
        errors.append(f'{a.defconfig} selects 16K pages but the core\'s arm64e series has no {CORE_PATCH}: '
                      'check out a UniXNU v2 core (IOS4Amethyst/UniXNU ios27-v2 or later)')
    switch = a.core / 'scripts/unixnu/config.py'
    if not switch.is_file() or 'def active_page_size' not in switch.read_text():
        errors.append(f'{a.defconfig} selects 16K pages but the core\'s scripts/unixnu has no page-size switch')
    if a.os:
        arch = profile_arch(a.os, a.device, a.core)
        if arch != 'arm64e':
            errors.append(f'{a.defconfig} selects 16K pages but OS profile {a.os} is {arch or "not found"}, '
                          'not arm64e')
    if not errors:
        print(f'{a.defconfig}: 16K pages; core carries {CORE_PATCH} and the page-size switch'
              + (f'; {a.os} is arm64e' if a.os else ''))
    return errors


def check_kernel(a):
    errors = []
    want = is_16k(parse(a.device / 'configs' / a.defconfig))
    objects = sorted((a.tree / 'build/xnu/ios-obj').glob('*_ARM64_BCM2837'))
    if not objects:
        return [f'no XNU object tree under {a.tree}/build/xnu/ios-obj']
    for obj in objects:
        records = sorted(obj.rglob('*.o.json')) + sorted(obj.rglob('*.cpo.json'))
        if not records:
            errors.append(f'{obj.name}: no compile records')
            continue
        flagged = {r for r in records if FLAG_RE.search(r.read_text(errors='replace'))}
        print(f'{obj.name}: {len(records)} compile records, {len(flagged)} with {FLAG}; '
              f'defconfig wants {"16K" if want else "4K"}')
        if not want:
            if flagged:
                sample = ', '.join(str(r.relative_to(obj)) for r in sorted(flagged)[:5])
                errors.append(f'{obj.name}: {len(flagged)} compile records were built for 16K pages '
                              f'(e.g. {sample}); clean the tree and rebuild')
            continue
        for key in KEY_RECORDS:
            found = [r for r in records if r.relative_to(obj).parts[0] == key[0] and r.name == key[1]]
            if not found:
                errors.append(f'{obj.name}: no {key[0]}/*/{key[1]} compile record')
            elif any(r not in flagged for r in found):
                errors.append(f'{obj.name}: {key[0]}/{key[1]} was compiled without {FLAG}; '
                              'the core did not build 16K pages, or the tree is stale')
        others = [r for r in records if r not in flagged]
        if others:
            sample = ', '.join(str(r.relative_to(obj)) for r in others[:5])
            print(f'warning: {obj.name}: {len(others)} records without {FLAG} (e.g. {sample})')
    return errors


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = p.add_subparsers(dest='command', required=True)
    d = sub.add_parser('defconfigs')
    d.add_argument('--device', type=Path, default=DEVICE)
    d.add_argument('--core', type=Path)
    c = sub.add_parser('core')
    c.add_argument('--device', type=Path, default=DEVICE)
    c.add_argument('--core', type=Path, required=True)
    c.add_argument('--defconfig', required=True)
    c.add_argument('--os')
    k = sub.add_parser('kernel')
    k.add_argument('--device', type=Path, default=DEVICE)
    k.add_argument('--tree', type=Path, required=True)
    k.add_argument('--defconfig', required=True)
    a = p.parse_args()
    if getattr(a, 'defconfig', None) and not re.fullmatch(r'[A-Za-z0-9_]+_defconfig', a.defconfig):
        raise SystemExit(f'not a defconfig name: {a.defconfig}')
    errors = {'defconfigs': check_defconfigs, 'core': check_core, 'kernel': check_kernel}[a.command](a)
    for error in errors:
        print('FAIL: ' + error, file=sys.stderr)
    if errors:
        return 1
    print(f'PASS: page size {a.command}')
    return 0


if __name__ == '__main__':
    sys.exit(main())
