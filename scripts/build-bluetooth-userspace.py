#!/usr/bin/env python3
"""Stage amethyst's Bluetooth user space for the GPU add-on, on Linux, without an Apple SDK or a Mac.

    build-bluetooth-userspace.py OUTPUT --os-root DIR --toolchain DIR

DIR (--os-root) is the 24A446 OS volume; only usr/sbin/bluetoothd is read, and it must have the hash native_ios27.py names. DIR (--toolchain) has
install/bin/clang and cctools-out/bin/ld, both built for arm64e.

OUTPUT gets, never to be committed (Apple's code is in it):
  bluetooth-bin/bluetoothd            the OS's daemon with drivers/QcaBluetooth's adapter, its own signature with new page hashes (same identifier,
                                      flags, entitlements): the owner's exception for Bluetooth to "keep signatures intact"
  bluetooth-bin/BlueTool              the donor's small XPC service, in place of the OS's
  bluetooth-bin/QcaBluetooth.runtime  names what this directory was built from; the kernel looks for it after the mount
  bluetooth-lib/QcaBTType0.dylib      the capability library the changed daemon loads
  report.json, build/
The kernel shows bluetooth-lib/ over /usr/lib and bluetooth-bin/ over /usr/sbin (patches/xnu/native-bluetooth-runtime-mounts.patch). The two
programs' code hashes go into the boot trust cache with addon-trustcache.py replace."""
import argparse, hashlib, importlib.util, json, plistlib, shutil, struct, subprocess, sys
from pathlib import Path

root = Path(__file__).resolve().parents[1]
kit, component = root / 'package/bluetooth/userland', root / 'drivers/QcaBluetooth'


def module(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    m = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(m)
    return m


sys.path.insert(0, str(component / 'tools'))
import native_ios27 as native   # noqa: E402
signer = module('adhoc_sign', root / 'scripts/adhoc-sign.py')
sha = lambda b: hashlib.sha256(b).hexdigest()
TARGET = 'arm64e-apple-ios27.0'
VERSION = ['-platform_version', 'ios', '27.0', '27.0']


def signature(data):
    """{slot: bytes} of the embedded signature."""
    off = next(struct.unpack_from('<I', data, o + 8)[0] for c, _, o in signer.cmds(data) if c == 0x1d)
    count = struct.unpack_from('>I', data, off + 8)[0]
    out = {}
    for i in range(count):
        slot, at = struct.unpack_from('>II', data, off + 12 + 8 * i)
        out[slot] = bytes(data[off + at:off + at + struct.unpack_from('>I', data, off + at + 4)[0]])
    return out


def run(*command, **kw):
    p = subprocess.run([str(c) for c in command], capture_output=True, text=True, **kw)
    if p.returncode:
        raise SystemExit(' '.join(map(str, command)) + '\n' + p.stdout + p.stderr)


def programs(build, toolchain):
    """BlueTool and QcaBTType0.dylib, unsigned. libSystem is a stand-in that only names the functions they import."""
    clang, ld = toolchain / 'install/bin/clang', toolchain / 'cctools-out/bin/ld'
    symbols = (kit / 'libSystem.symbols').read_text().split()
    (build / 'libSystem.s').write_text('.data\n' + ''.join(f'.globl {s}\n{s}: .quad 0\n' for s in symbols))
    run(clang, '-target', 'arm64-apple-ios27.0', '-c', build / 'libSystem.s', '-o', build / 'libSystem.o')
    # ld64 refuses a library that does not link libSystem, libSystem itself included; lld makes the stand-in, and ld64 reads only its names.
    stub = build / 'libSystem.dylib'
    run('ld64.lld', '-dylib', '-arch', 'arm64', *VERSION, '-install_name', '/usr/lib/libSystem.B.dylib', '-current_version', '1351',
        '-compatibility_version', '1', '-o', stub, build / 'libSystem.o')
    data = bytearray(stub.read_bytes())
    struct.pack_into('<I', data, 8, 0x80000002)
    stub.write_bytes(data)
    (build / 'qbt_ios27_layout.h').write_text(native.layout_header())
    for source, flags, link in (('BlueTool', ['-fblocks'], []),
                                ('Type0', ['-fvisibility=hidden', '-I', build], ['-dylib', '-install_name', native.NATIVE_DYLIB.decode()])):
        run(clang, '-target', TARGET, '-nostdlibinc', '-isystem', kit / 'include', '-O2', '-Wall', '-Wextra', '-Werror', '-fstack-protector-strong', *flags,
            '-c', component / f'userland/{source}.c', '-o', build / f'{source}.o')
        run(ld, '-arch', 'arm64e', *VERSION, '-fixup_chains', '-no_encryption', *link, '-o', build / f'{source}.unsigned', build / f'{source}.o', stub)


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('output', type=Path)
    p.add_argument('--os-root', type=Path, required=True)
    p.add_argument('--toolchain', type=Path, required=True)
    a = p.parse_args()
    out = a.output.resolve()
    if (out / 'report.json').exists() or not out.exists() or not any(out.iterdir()):
        shutil.rmtree(out, ignore_errors=True)   # an earlier result of this script, or nothing
    else:
        raise SystemExit(f'{out} holds something else')
    build = out / 'build'
    for d in (build, out / 'bluetooth-bin', out / 'bluetooth-lib'):
        d.mkdir(parents=True)

    source = a.os_root / 'usr/sbin/bluetoothd'
    image = native.NativeImage(source).vendor_routing().volatile_root_keys().h4_shutdown().capability_adapter()
    before = source.read_bytes()
    daemon, daemon_hash, pages = signer.resign(image.data)
    old, new = signature(before), signature(daemon)
    assert len(daemon) == len(before) and set(old) == set(new) and all(old[k] == new[k] for k in old if k)   # entitlements, requirements
    ho, special = struct.unpack_from('>I', old[0], 16)[0], struct.unpack_from('>I', old[0], 24)[0]
    assert old[0][:ho] == new[0][:ho] and special   # identifier, flags, special slots
    changed = {i for i in range(len(before)) if before[i:i + 1] != daemon[i:i + 1]} if len(before) < 1 << 26 else set()
    limit = struct.unpack_from('>I', old[0], 32)[0]
    listed = set()
    for q in image.patches:
        at = image.offset(int(q['address'], 16))
        listed |= set(range(at, at + 4 * len(q['patched'])))
    cave = range(image.offset(native.CAVE), image.offset(image.cursor - 1) + 1)
    assert all(i in listed or i in cave for i in changed if i < limit), 'a change outside the reported patches'
    assert signer.resign(daemon)[2] == []

    programs(build, a.toolchain.resolve())
    entitlements = plistlib.dumps({'com.apple.private.security.no-container': True})
    tool, tool_hash = signer.build((build / 'BlueTool.unsigned').read_bytes(), 'org.unixnu.bluetooth.BlueTool', entitlements)
    library, library_hash = signer.build((build / 'Type0.unsigned').read_bytes(), 'org.unixnu.bluetooth.Type0', None)
    files = {'bluetooth-bin/bluetoothd': (daemon, daemon_hash), 'bluetooth-bin/BlueTool': (tool, tool_hash),
             'bluetooth-lib/QcaBTType0.dylib': (library, library_hash)}
    for name, (data, _) in files.items():
        (out / name).write_bytes(data)
        (out / name).chmod(0o755)
    marker = dict(native_input_sha256=native.ORIGINAL_SHA256, files={n: sha(d) for n, (d, _) in files.items()})
    (out / 'bluetooth-bin/QcaBluetooth.runtime').write_text(json.dumps(marker, sort_keys=True) + '\n')
    (out / 'bluetooth-bin/QcaBluetooth.runtime').chmod(0o644)
    report = dict(target=TARGET, hardware_verified=False, files={n: dict(sha256=sha(d), bytes=len(d), cdhash=h) for n, (d, h) in files.items()},
                  daemon=dict(changed_pages=len(pages), changed_bytes=sum(i < limit for i in changed), original_cdhash=hashlib.sha256(old[0]).hexdigest()[:40]),
                  patch=image.report())
    (out / 'report.json').write_text(json.dumps(report, indent=2) + '\n')
    for n, f in report['files'].items():
        print(f'{n}: {f["bytes"]} bytes, code hash {f["cdhash"]}')
    print(f'bluetoothd: {len(pages)} of 3161 signed pages changed, {report["daemon"]["changed_bytes"]} bytes of code and data; signature otherwise as the OS\'s')


if __name__ == '__main__':
    main()
