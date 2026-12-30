#!/usr/bin/env python3
"""Make an amethyst D94 test image Apple-ID ready: flip the /chosen switches, wire the auth add-on files.

Everything is off by default in the kernel (owner-compat-inject.patch, ios-auth-compat-addon-mount.patch,
BootWatchdogPolicy.c, amethyst-jetsam-floor.patch).  A boot test of Apple ID / iCloud / App Store /
Apple Music therefore needs three /chosen u32 switches — plus the Jetsam floor property, which is a
value rather than a switch — plus AppleAuthStore's userspace in the GPU add-on:

  amethyst-ios-auth-compat=1   owner-compat-inject exec + AMFI rules: DYLD_INSERT_LIBRARIES=
                               /usr/lib/libunixnu_apple_auth_store.dylib into the Apple ID / iCloud / APNs
                               daemons (identityservicesd, akd, accountsd, appleaccountd, Preferences,
                               Family, astrod, cdpd, cloudd, apsd, ...), and the add-on lib/ + bin/ mounts
  amethyst-ios-store-compat=1  the same for the App Store / installd / passd / Music rule (AppStore,
                               itunesstored, appstored, storekitd, Music, installd, passd, ...)
  amethyst-auth-jobs=1         BootWatchdogPolicy: leave the four Apple ID jobs (identityservicesd,
                               familycircled, amsengagementd, adid) enabled although sheng-lite=1 would
                               disable them, so the daemons can run at all
  amethyst-jetsam-floor=512    the fourth /chosen u32 is not a switch: the value IS the Jetsam memory
                               limit floor in MiB (amethyst-jetsam-floor.patch). iOS 27 ignored the job
                               plist JetsamProperties dict and killed unixnu-sapd at InactiveHard 6 MB
                               107 s into kaud175 (stock iconservicesagent and wifi.supplicant too); the
                               sealed OS jetsamproperties database cannot be edited. 0/missing/wrong size
                               leaves the kernel untouched.

and, on the image side, the auth userspace output of .github/workflows/ios27-auth-userspace.yml
(lib/libunixnu_apple_auth_store.dylib, bin/unixnu-anisetted, xpc/launchd.plist + .sig) folded into the
add-on and its trust cache with scripts/bringup-24A446/addon-trustcache.py:

  adddir ADDON OUT lib out/auth-userspace/lib bin out/auth-userspace/bin   (the two mount sources)
  adddir ADDON OUT xpc out/auth-userspace/xpc                              (the launchd cache + signature)
  trusthash ADDON TRUSTCACHE OUT out/auth-userspace/xpc/launchd.plist.sig  (its CDHash into the boot TC)
  replace the add-on and trust cache in payload.fat
  python3 scripts/adt-chosen-u32.py IN.adt OUT.adt amethyst-ios-auth-compat=1 amethyst-ios-store-compat=1
                                                    amethyst-auth-jobs=1 amethyst-jetsam-floor=512
  boot with gpu-addon=1 (the mount block lives in native_gpu_addon_prepare) and sheng-lite=1 unchanged

This script does the ADT part and checks that the add-on / trust cache / boot line are consistent with
what the kernel will do; the add-on and payload edits stay with addon-trustcache.py and mcopy (the same
way the other add-ons are packed). Host only: it writes an ADT and prints the commands, nothing else.
"""
import argparse
import importlib.util
import struct
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
ADT_SCRIPT = ROOT / 'scripts/adt-chosen-u32.py'
PROFILE = ROOT / 'profiles/os/ios-27.0.1-24A446-d94ap/patches/xnu-12377'

# The three switches, and the values the kernel compares against (nonzero u32, 4 bytes).
SWITCHES = ('amethyst-ios-auth-compat', 'amethyst-ios-store-compat', 'amethyst-auth-jobs')
# kaud175: the Jetsam memory-limit floor (MiB), amethyst-jetsam-floor.patch. Not a boolean: the u32 value
# IS the floor. iOS 27 kills unixnu-sapd with "InactiveHard 6 MB (fatal)" 107 s after boot (and stock
# iconservicesagent at 15 MB) because the job plist's JetsamProperties dict is no longer honoured and the
# sealed OS volume's jetsamproperties database cannot be edited. 512 MiB also covers iconservicesagent
# and wifi.supplicant; the kernel ignores a missing, zero or out-of-range (1..8192) value.
JETSAM_FLOOR_SWITCH = 'amethyst-jetsam-floor'
JETSAM_FLOOR_MB = 512
DYLIB = 'libunixnu_apple_auth_store.dylib'
ANISETTED = 'unixnu-anisetted'
AUTH_LIB_SOURCE = f'/private/var/ngpu/lib/{DYLIB}'
AUTH_BIN_SOURCE = f'/private/var/ngpu/bin/{ANISETTED}'


def load_adt_chosen():
    spec = importlib.util.spec_from_file_location('adt_chosen_u32', ADT_SCRIPT)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def find_property(blob, node_name, prop):
    """The u32 value a /chosen property holds, or None."""
    adt = load_adt_chosen().adt
    tree, _ = adt.parse(blob)
    for child in tree[1]:
        if adt.node_name(child) != node_name:
            continue
        for p in child[0]:
            if p[0] == prop and len(p[1]) == 4:
                return struct.unpack('<I', p[1])[0]
        return None
    return None


def check_addon(addon_path, tc_path):
    """The add-on carries the two mount sources and the trust cache covers every program in it."""
    spec = importlib.util.spec_from_file_location('addon_tc', ROOT / 'scripts/bringup-24A446/addon-trustcache.py')
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    addon = addon_path.read_bytes()
    files = module.addon_files(addon)
    problems = []
    for name in (f'lib/{DYLIB}', f'bin/{ANISETTED}'):
        if name not in files:
            problems.append(f'{name} is not in the add-on (run addon-trustcache.py adddir lib/bin first)')
    if tc_path:
        tc = tc_path.read_bytes()
        hashes = module.addon_cdhashes(addon)
        for h in hashes:
            if h not in tc:
                problems.append(f'CDHash {h.hex()} from the add-on is not in the trust cache')
                break
    return sorted(n for n in files if n.startswith(('lib/', 'bin/', 'xpc/'))), problems


def boot_line_bytes(toml_path):
    """The boot command line length pack.sh enforces (1,023 bytes)."""
    text = toml_path.read_text()
    for line in text.splitlines():
        if line.startswith('args = "'):
            return len(line[len('args = "'):-1])
    return None


def load_addon_tc():
    spec = importlib.util.spec_from_file_location('addon_tc', ROOT / 'scripts/bringup-24A446/addon-trustcache.py')
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def fold_auth(addon_path, tc_path, auth_out, out_addon, out_tc):
    """addon-trustcache.py adddir x2 + trusthash, in-process: the auth lib/bin/xpc into the add-on and its
    launchd cache signature CDHash into the boot trust cache. Returns a list of problems."""
    import os
    module = load_addon_tc()
    problems = []
    addon = addon_path.read_bytes()
    keep = module.addon_packed(addon)
    files = module.addon_files(addon)
    added = {}
    for prefix, directory in (('lib', auth_out / 'lib'), ('bin', auth_out / 'bin'), ('xpc', auth_out / 'xpc')):
        if not directory.is_dir():
            problems.append(f'{directory} is missing (the auth userspace build output)')
            continue
        for path in sorted(directory.rglob('*')):
            if path.is_file():
                added[f'{prefix}/{path.relative_to(directory).as_posix()}'] = (
                    os.stat(path).st_mode & 0o777, path.read_bytes())
    if not added:
        return problems + [f'{auth_out}: no auth files to fold in']
    real = {**{k: v for k, v in files.items() if not k.endswith('.publish') and k not in added}, **added,
            **{k: v for k, v in files.items() if k.endswith('.publish')}}
    out = module.build_addon(real, keep)
    assert module.addon_files(out) == real
    if len(out) > 64 << 20:
        return problems + ['the add-on would exceed the 64 MiB DarwinBoot cap']
    out_addon.write_bytes(out)

    tc = tc_path.read_bytes()
    mods = module.modules(tc)
    assert module.build(mods) == tc, 'trust cache does not round-trip'
    uuid, entries = mods[1]
    owned = module.addon_cdhashes(out)
    template = next((e for e in entries if e[:20] in owned), None)
    if template is None:
        return problems + ['no trust cache module 1 entry for the add-on: run addon-trustcache.py replace first']
    have = {e[:20] for _, en in mods for e in en}
    added_entries = []
    # The add-on's new Mach-O programs (the auth dylib and daemons) get their own entries, as replace does.
    for h, (name, hash_type) in owned.items():
        if h in have:
            continue
        added_entries.append(h + bytes([hash_type]) + template[21:])
        have.add(h)
    # The merged launchd cache's detached signature, as trusthash does.
    sigs = sorted((auth_out / 'xpc').glob('*.sig'))
    if not sigs:
        problems.append(f'{auth_out}/xpc has no *.sig to trust (the merged launchd.plist.sig)')
    for path in sigs:
        hash_type, h = module.detached_cdhash(path.read_bytes())
        if h in have:
            problems.append(f'trust cache already has {h.hex()} ({path.name})')
            continue
        added_entries.append(h + bytes([hash_type]) + template[21:])
        have.add(h)
    if added_entries:
        mods[1] = (uuid, sorted(entries + added_entries, key=lambda e: e[:20]))
        out_tc.write_bytes(module.build(mods))
    else:
        out_tc.write_bytes(tc)
    return problems


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('in_adt', type=Path)
    parser.add_argument('out_adt', type=Path)
    parser.add_argument('--addon', type=Path, help='the gpu add-on that will be packed (to check the auth files)')
    parser.add_argument('--trustcache', type=Path, help='the boot trust cache that will be packed')
    parser.add_argument('--toml', type=Path, help='the unixnu.toml of the image (for the boot line check)')
    parser.add_argument('--auth-userspace', type=Path,
                        help='the build-amethyst-auth-userspace.py output (lib/, bin/, xpc/) to fold into the add-on')
    parser.add_argument('--out-addon', type=Path, help='where the folded add-on goes (with --auth-userspace)')
    parser.add_argument('--out-trustcache', type=Path, help='where the folded trust cache goes (with --auth-userspace)')
    parser.add_argument('--apply', action='store_true', help='write out_adt (default: check and print only)')
    args = parser.parse_args()

    if not args.in_adt.is_file():
        raise SystemExit(f'{args.in_adt}: no such ADT')
    if args.out_adt.exists() and args.out_adt.samefile(args.in_adt):
        raise SystemExit('write the ADT to another file')
    blob = args.in_adt.read_bytes()

    # 1. What the ADT says now: the three switches, and gpu-addon=1 as a boot arg is not in the ADT.
    #    The Jetsam memory-limit floor is the one /chosen property whose value is not 1 (it is MiB).
    wanted = [(name, 1) for name in SWITCHES] + [(JETSAM_FLOOR_SWITCH, JETSAM_FLOOR_MB)]
    names = tuple(n for n, _ in wanted)
    before = {name: find_property(blob, 'chosen', name) for name in names}
    missing = [n for n in SWITCHES if not before[n]]
    module = load_adt_chosen()
    out = module.apply(blob, wanted)
    after = {name: find_property(out, 'chosen', name) for name in names}
    assert all(after[n] == 1 for n in SWITCHES), after
    assert after[JETSAM_FLOOR_SWITCH] == JETSAM_FLOOR_MB, after
    # Only those properties change: every other /chosen property and node is byte-identical.
    tree_before, _ = module.adt.parse(blob)
    tree_after, _ = module.adt.parse(out)
    for a, b in zip(tree_before[1], tree_after[1]):
        if module.adt.node_name(a) != 'chosen':
            assert a == b, 'a node other than /chosen changed'
    chosen_before = next(c for c in tree_before[1] if module.adt.node_name(c) == 'chosen')
    chosen_after = next(c for c in tree_after[1] if module.adt.node_name(c) == 'chosen')
    kept_before = {p[0]: p for p in chosen_before[0] if p[0] not in names}
    kept_after = {p[0]: p for p in chosen_after[0] if p[0] not in names}
    assert kept_before == kept_after, 'a /chosen property other than the switches changed'

    # 2. The add-on / trust cache / boot line the test image will use.
    problems = []
    check_addon_path, check_tc_path = args.addon, args.trustcache
    if args.auth_userspace:
        if not (args.out_addon and args.out_trustcache):
            raise SystemExit('--auth-userspace needs --out-addon and --out-trustcache')
        if not args.addon or not args.trustcache:
            raise SystemExit('--auth-userspace folds into the --addon/--trustcache the image uses')
        fold_problems = fold_auth(args.addon, args.trustcache, args.auth_userspace, args.out_addon, args.out_trustcache)
        problems += fold_problems
        check_addon_path, check_tc_path = args.out_addon, args.out_trustcache
    if check_addon_path:
        found, addon_problems = check_addon(check_addon_path, check_tc_path)
        problems += addon_problems
        print('add-on auth entries:', ', '.join(found) if found else '(none)')
    if args.toml:
        n = boot_line_bytes(args.toml)
        print(f'boot line: {n} bytes (limit 1023)')
        if n is None or n > 1023:
            problems.append(f'boot line is {n} bytes, limit 1023')
        if 'gpu-addon=1' not in args.toml.read_text():
            problems.append('gpu-addon=1 is not a boot arg: the auth add-on mount lives in native_gpu_addon_prepare')
        if 'sheng-lite=1' not in args.toml.read_text():
            problems.append('sheng-lite=1 is not a boot arg: amethyst-auth-jobs=1 only filters that list')

    print('switches:', ', '.join(f'{n}={before[n]} -> 1' for n in SWITCHES))
    print(f'jetsam floor: {JETSAM_FLOOR_SWITCH}={before[JETSAM_FLOOR_SWITCH]} -> {JETSAM_FLOOR_MB} (MiB, amethyst-jetsam-floor.patch)')
    if missing:
        print('absent before:', ', '.join(missing))
    print(f'what the kernel will do: DYLD_INSERT_LIBRARIES -> /usr/lib/{DYLIB} in the Apple ID and store daemon sets;'
          f'\n  mount {AUTH_LIB_SOURCE} over /usr/lib and {AUTH_BIN_SOURCE} over /usr/libexec,'
          ' gated on gpu-addon=1;'
          f'\n  floor active/inactive jetsam limits below {JETSAM_FLOOR_MB} MiB'
          ' (unixnu-sapd died at InactiveHard 6 MB on kaud175)')
    if problems:
        print('PROBLEMS:')
        for p in problems:
            print('  -', p)
    if args.apply:
        args.out_adt.write_bytes(out)
        print(f'wrote {args.out_adt}')
    else:
        print('(check only; pass --apply to write the ADT)')
    return 1 if problems else 0


if __name__ == '__main__':
    sys.exit(main())
