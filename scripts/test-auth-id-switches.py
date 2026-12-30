#!/usr/bin/env python3
"""Host test for scripts/bringup-24A446/auth-id-switches.py (the Apple ID test-image preparation).

Builds a tiny Apple device tree (a /chosen with two properties and a second node) and a tiny
add-on + trust cache out of addon-trustcache.py's own builders, then runs the helper as a
subprocess and checks:

  - the three /chosen u32 switches (amethyst-ios-auth-compat, amethyst-ios-store-compat,
    amethyst-auth-jobs) are set to 1, the Jetsam floor property (amethyst-jetsam-floor) to 512 MiB,
    and every other node and property is byte-identical
  - without --apply the ADT is not written
  - a check against an add-on that has no auth files reports the two missing mount sources
  - --auth-userspace folds lib/, bin/ and xpc/ into the add-on, and the detached signature's CDHash
    into the boot trust cache (module 1), and the check then passes
  - the boot-arg checks: gpu-addon=1 and sheng-lite=1 must be in the toml, boot line <= 1023 bytes

Host only: no macOS build, no phone.
"""
import hashlib
import importlib.util
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
HELPER = ROOT / 'scripts/bringup-24A446/auth-id-switches.py'
ADT_PROPS = ROOT / 'scripts/bringup-24A446/adt-product-props.py'
ADDON_TC = ROOT / 'scripts/bringup-24A446/addon-trustcache.py'


def module(path, name):
    spec = importlib.util.spec_from_file_location(name, path)
    m = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(m)
    return m


adt = module(ADT_PROPS, 'adt_props')
atc = module(ADDON_TC, 'addon_tc')


def make_adt():
    """A minimal tree: /chosen with name, a u32 and a string; a /defaults node with one prop."""
    chosen = ([('name', b'chosen\0', 0),
               ('random-seed', bytes(range(32)), 0),
               ('board-id', b'Mac-amethyst\0', 0)], [])
    defaults = ([('name', b'defaults\0', 0),
                 ('sleep-disabled', struct.pack('<I', 1), 0)], [])
    return adt.serialize(([('name', b'/\0', 0)], [chosen, defaults]))


def find(blob, node, prop):
    tree, _ = adt.parse(blob)
    for child in tree[1]:
        if adt.node_name(child) == node:
            for name, data, _ in child[0]:
                if name == prop and len(data) == 4:
                    return struct.unpack('<I', data)[0]
    return None


def make_macho(token):
    """A thin signed Mach-O stub whose CodeDirectory gives a deterministic CDHash for token."""
    # A 64-bit Mach-O header with one LC_CODE_SIGNATURE pointing at a superblob with one CodeDirectory.
    # The CDHash is sha256 over the CodeDirectory blob; the content of the CD is token-dependent.
    cd = bytearray(0x40)
    cd[0:4] = struct.pack('>I', 0xfade0c02)
    cd[4:8] = struct.pack('>I', len(cd))
    cd[37] = 2   # sha256
    cd[8:8 + len(token)] = token
    digest = hashlib.sha256(bytes(cd)).digest()
    superblob = struct.pack('>III', 0xfade0cc0, 0, 1) + struct.pack('>II', 0, 0x0c + 8)
    superblob += bytes(cd)
    sig = superblob
    header = bytearray(32)
    header[0:4] = b'\xcf\xfa\xed\xfe'
    header[16:20] = struct.pack('<I', 1)
    # LC_CODE_SIGNATURE: cmd 0x1d, size 16, offset, length
    cmd = struct.pack('<IIII', 0x1d, 16, 32 + 16, len(sig))
    body = bytes(header) + cmd
    return body + sig, digest[:20]


def run_helper(*args):
    return subprocess.run([sys.executable, str(HELPER), *map(str, args)],
                          capture_output=True, text=True)


def main():
    with tempfile.TemporaryDirectory(prefix='auth-id-') as d:
        d = Path(d)
        original = make_adt()
        (d / 'in.adt').write_bytes(original)

        # 1. Check only: nothing written, exit 0 when nothing is wrong.
        out = d / 'out.adt'
        r = run_helper(d / 'in.adt', out)
        assert r.returncode == 0, r.stdout + r.stderr
        assert not out.exists(), 'wrote the ADT without --apply'
        assert find(original, 'chosen', 'amethyst-ios-auth-compat') is None

        # 2. --apply sets the three switches to 1 and changes nothing else; the Jetsam floor property
        #    gets the MiB value (512), not 1: the kernel reads the u32 as the floor.
        r = run_helper(d / 'in.adt', out, '--apply')
        assert r.returncode == 0, r.stdout + r.stderr
        new = out.read_bytes()
        for name in ('amethyst-ios-auth-compat', 'amethyst-ios-store-compat', 'amethyst-auth-jobs'):
            assert find(new, 'chosen', name) == 1, name
        assert find(new, 'chosen', 'amethyst-jetsam-floor') == 512, 'jetsam floor value'
        assert 'amethyst-jetsam-floor' in r.stdout and '512' in r.stdout and 'jetsam floor' in r.stdout, r.stdout
        tree_a, _ = adt.parse(original)
        tree_b, _ = adt.parse(new)
        for a, b in zip(tree_a[1], tree_b[1]):
            if adt.node_name(a) == 'chosen':
                continue
            assert a == b, 'a node other than /chosen changed'
        chosen_b = next(c for c in tree_b[1] if adt.node_name(c) == 'chosen')
        kept = {p[0]: p for p in chosen_b[0] if not p[0].startswith('amethyst-ios')
                and p[0] not in ('amethyst-auth-jobs', 'amethyst-jetsam-floor')}
        assert kept['random-seed'][1] == bytes(range(32)) and kept['board-id'][1] == b'Mac-amethyst\0'
        assert 'name' in kept
        # Idempotent: applying again gives the same tree.
        out2 = d / 'out2.adt'
        r = run_helper(out, out2, '--apply')
        assert r.returncode == 0 and out2.read_bytes() == new, 'not idempotent'
        # Writing onto the input is refused.
        r = run_helper(d / 'in.adt', d / 'in.adt', '--apply')
        assert r.returncode != 0 and 'another file' in (r.stdout + r.stderr)

        # 3. An add-on without the auth files: the check reports both mount sources.
        macho, _ = make_macho(b'gpu-bundle')
        addon = atc.build_addon({'addons/Metal.bundle/Metal': (0o600, macho)}, None)
        (d / 'addon.bin').write_bytes(addon)
        h = atc.cdhashes(macho)[0]
        uid = bytes(range(16))
        mods = [(uid, []) , (uid, [h[1] + bytes([h[0], 0, 0, 0])])]
        tc = atc.build(mods)
        assert atc.build(atc.modules(tc)) == tc
        (d / 'tc.bin').write_bytes(tc)
        r = run_helper(d / 'in.adt', d / 'out.adt', '--addon', d / 'addon.bin', '--trustcache', d / 'tc.bin')
        assert r.returncode == 1, r.stdout
        assert 'lib/libunixnu_apple_auth_store.dylib is not in the add-on' in r.stdout, r.stdout
        assert 'bin/unixnu-anisetted is not in the add-on' in r.stdout, r.stdout

        # 4. --auth-userspace folds lib/, bin/, xpc/ in; the signature's CDHash enters module 1.
        userspace = d / 'auth-userspace'
        (userspace / 'lib').mkdir(parents=True)
        (userspace / 'bin').mkdir()
        (userspace / 'xpc').mkdir()
        dylib, dylib_h = make_macho(b'dylib-token')
        anisetted, anisetted_h = make_macho(b'anisetted-token')
        (userspace / 'lib/libunixnu_apple_auth_store.dylib').write_bytes(dylib)
        (userspace / 'bin/unixnu-anisetted').write_bytes(anisetted)
        (userspace / 'xpc/launchd.plist').write_bytes(b'<plist/>')
        # A detached signature superblob: one CodeDirectory in slot 0 (what codesign --detached writes).
        cd = bytearray(0x40)
        cd[0:4] = struct.pack('>I', 0xfade0c02)
        cd[4:8] = struct.pack('>I', len(cd))
        cd[37] = 2
        cd[8:24] = hashlib.sha256(b'launchd-cache').digest()[:16]
        sig = struct.pack('>III', 0xfade0cc0, 0, 1) + struct.pack('>II', 0, 0x0c + 8) + bytes(cd)
        (userspace / 'xpc/launchd.plist.sig').write_bytes(sig)
        sig_type, sig_hash = atc.detached_cdhash(sig)
        out_addon, out_tc = d / 'addon-out.bin', d / 'tc-out.bin'
        r = run_helper(d / 'in.adt', d / 'out.adt', '--addon', d / 'addon.bin', '--trustcache', d / 'tc.bin',
                       '--auth-userspace', userspace, '--out-addon', out_addon, '--out-trustcache', out_tc)
        assert r.returncode == 0, r.stdout + r.stderr
        files = atc.addon_files(out_addon.read_bytes())
        for name in ('lib/libunixnu_apple_auth_store.dylib', 'bin/unixnu-anisetted',
                     'xpc/launchd.plist', 'xpc/launchd.plist.sig'):
            assert name in files, name
        assert files['lib/libunixnu_apple_auth_store.dylib'][1] == dylib
        assert files['bin/unixnu-anisetted'][1] == anisetted
        assert 'addons/Metal.bundle/Metal' in files, 'the existing add-on files are kept'
        assert atc.addon_files(out_addon.read_bytes())['addons/Metal.bundle/Metal'][1] == macho
        # The original add-on and trust cache are untouched.
        assert (d / 'addon.bin').read_bytes() == addon and (d / 'tc.bin').read_bytes() == tc
        tc2 = atc.modules(out_tc.read_bytes())
        entries = {e[:20] for _, en in tc2 for e in en}
        for h in (dylib_h, anisetted_h, sig_hash, h[1]):
            assert h in entries, h.hex()
        assert len(entries) == 4, entries
        # The detached signature entry keeps the template's flags/category.
        e = next(e for e in tc2[1][1] if e[:20] == sig_hash)
        assert e[20] == sig_type, (e[20], sig_type)

        # 5. After folding, the check passes.
        r = run_helper(d / 'in.adt', d / 'out.adt', '--addon', out_addon, '--trustcache', out_tc)
        assert r.returncode == 0, r.stdout
        assert 'lib/libunixnu_apple_auth_store.dylib' in r.stdout and 'bin/unixnu-anisetted' in r.stdout
        for name in ('xpc/launchd.plist', 'xpc/launchd.plist.sig'):
            assert name in r.stdout, r.stdout

        # 6. The boot-arg checks: gpu-addon=1, sheng-lite=1, boot line length.
        def toml(args_line):
            return 'args = "%s"\n' % args_line
        good = d / 'good.toml'
        good.write_text(toml('gpu-addon=1 sheng-lite=1 ' + 'x ' * 400))
        r = run_helper(d / 'in.adt', d / 'out.adt', '--toml', good)
        assert r.returncode == 0, r.stdout
        assert 'boot line: ' in r.stdout and '(limit 1023)' in r.stdout
        no_gpu = d / 'no-gpu.toml'
        no_gpu.write_text(toml('sheng-lite=1 x'))
        r = run_helper(d / 'in.adt', d / 'out.adt', '--toml', no_gpu)
        assert r.returncode == 1 and 'gpu-addon=1 is not a boot arg' in r.stdout, r.stdout
        no_lite = d / 'no-lite.toml'
        no_lite.write_text(toml('gpu-addon=1 x'))
        r = run_helper(d / 'in.adt', d / 'out.adt', '--toml', no_lite)
        assert r.returncode == 1 and 'sheng-lite=1 is not a boot arg' in r.stdout, r.stdout
        long_line = d / 'long.toml'
        long_line.write_text(toml('gpu-addon=1 sheng-lite=1 ' + 'y' * 1100))
        r = run_helper(d / 'in.adt', d / 'out.adt', '--toml', long_line)
        assert r.returncode == 1 and 'limit 1023' in r.stdout, r.stdout

    # 7. The switch names the helper sets are exactly the ones the kernel patches and the watchdog read.
    owner = (ROOT / 'profiles/os/ios-27.0.1-24A446-d94ap/patches/xnu-12377/owner-compat-inject.patch').read_text()
    mount = (ROOT / 'profiles/os/ios-27.0.1-24A446-d94ap/patches/xnu-12377/ios-auth-compat-addon-mount.patch').read_text()
    policy = (ROOT / 'package/BootWatchdogPolicy.c').read_text()
    text = HELPER.read_text()
    for name in ('amethyst-ios-auth-compat', 'amethyst-ios-store-compat'):
        assert name in owner and name in mount and name in text, name
    assert 'amethyst-auth-jobs' in policy and 'amethyst-auth-jobs' in text
    assert '"amethyst-auth-jobs"' in policy or 'amethyst-auth-jobs' in policy
    for path in ('/private/var/ngpu/lib/libunixnu_apple_auth_store.dylib', '/usr/lib/libunixnu_apple_auth_store.dylib'):
        assert path in mount, path
    assert '/private/var/ngpu/bin/unixnu-anisetted' in mount
    assert 'libunixnu_apple_auth_store.dylib' in text and 'unixnu-anisetted' in text
    # The Jetsam floor property is read by the kernel patch amethyst-jetsam-floor.patch: the patch is
    # in the OS profile series, reads /chosen amethyst-jetsam-floor as a 4-byte u32 and floors both
    # active and inactive limits below the value (MiB).
    jetsam = (ROOT / 'profiles/os/ios-27.0.1-24A446-d94ap/patches/xnu-12377/amethyst-jetsam-floor.patch')
    jetsam_text = jetsam.read_text()
    assert 'amethyst-jetsam-floor' in jetsam_text and 'chosen' in jetsam_text, 'jetsam patch: property name'
    assert 'SecureDTGetProperty' in jetsam_text and 'SecureDTLookupEntry' in jetsam_text, 'jetsam patch: DT lookup'
    assert 'active_limit' in jetsam_text and 'inactive_limit' in jetsam_text, 'jetsam patch: limits'
    assert 'memstat_set_memlimits_locked' in jetsam_text, 'jetsam patch: anchor'
    series = (ROOT / 'profiles/os/ios-27.0.1-24A446-d94ap/patches/xnu/series').read_text().splitlines()
    assert '../xnu-12377/amethyst-jetsam-floor.patch' in series, 'jetsam patch not in the os series'
    assert 'amethyst-jetsam-floor' in text and '512' in text
    assert 'JETSAM_FLOOR_MB = 512' in text, 'floor value'
    print('PASS: auth-id-switches.py: three /chosen switches and the jetsam floor set and nothing else '
          'changed, add-on fold + trust cache entry, missing files and boot-arg checks, switch names '
          'match the kernel patches, jetsam floor patch in the OS series')


if __name__ == '__main__':
    main()
