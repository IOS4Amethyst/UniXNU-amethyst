#!/usr/bin/env python3
"""Pinned, kernel-only D94 GPU relink; runtime pool contract remains unqualified."""
import argparse
import difflib
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import tarfile
import tomllib

ENCRYPTED = '97abd8851a49cf26454f388e65e2932c415ecd7b9f53a2eb21f9819e056f9d84'
ARCHIVE = '55306686df38f029f64fc903e2de69bf83504858b4b0ca305ee9c12565c0d4ab'
NAME = 'libAmethystAdreno.qualification.late.a'
# The qualification each CPU page size links (d94-gpu-compile.yml page_size): run id, encrypted artifact, archive.
# PAGE_SIZE is inlined in every object, so a kernel takes only the archive compiled for its own page size.
QUALIFICATIONS = {
    4096: ('50462646150', ENCRYPTED, ARCHIVE),
    # d94-gpu-compile.yml page_size=16k on gpu/16k 3d940af (NativeAdreno 6cde630 + overlays + a810-16k-cpu-pages).
    16384: ('50706232254', 'a4d2ef55f58145dfb048fd72de8a3f97e7af673274ee4bd1478229acddcc75d1',
            'b635f490da58f391459bc3e7a0b9065ac0493f5f49afbd6560ebb22f869b3a24'),
}
GPU_DEFCONFIGS = {'amethyst_defconfig': 4096, 'ios27_data_defconfig': 4096,
                  'amethyst_16k_defconfig': 16384, 'ios27_data_16k_defconfig': 16384}
# Headers UniXNU v2's arch patches extend (declarations, a flag, a 16K block compiled out under 4K pages):
# thread_group.h (arm64-ui-critical-tg-ageout, arm64-connectivity-tg-isolation), kern_memorystatus.h
# (arm64-memorystatus-idle-warn), caches_internal.h (arm64-hotpath-cache-idle), BCM2837.h (arm64-bcm2837-16k-option).
ADDITIVE_HEADERS = {'osfmk/kern/thread_group.h', 'bsd/sys/kern_memorystatus.h', 'osfmk/arm/caches_internal.h',
                    'pexpert/pexpert/arm64/BCM2837.h'}


def require(ok, message):
    if not ok:
        raise ValueError(message)


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def builder():
    spec = importlib.util.spec_from_file_location('gpu', Path(__file__).with_name('build-amethyst-adreno-archive.py'))
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def pins(page_bytes):
    require(QUALIFICATIONS.get(page_bytes), f'no GPU qualification pinned for {page_bytes}-byte CPU pages')
    return QUALIFICATIONS[page_bytes]


def validate(directory, page_bytes=None):
    report = json.loads((directory / 'qualification.json').read_text())
    # Qualifications from before d94-gpu-compile.py recorded cpu_page_bytes were all 4 KiB.
    recorded = report.get('cpu_page_bytes', 4096)
    require(page_bytes is None or recorded == page_bytes, f'archive compiled for {recorded}-byte pages, kernel uses {page_bytes}')
    archive = pins(recorded)[2]
    require(sha(directory / NAME) == archive == report['archive']['sha256'], 'archive hash mismatch')
    members = subprocess.check_output(['llvm-ar', 't', str(directory / NAME)], text=True).splitlines()
    members = [n for n in members if not n.startswith('__.SYMDEF')]
    require(members == report['archive']['members'] and len(members) == 39, 'archive inventory mismatch')
    require('NativeAdrenoAccelerator.late.o' in members and 'NativeAdrenoAccelerator.o' not in members,
            'requires late constructor only')
    for name in members:
        raw = subprocess.check_output(['llvm-ar', 'p', str(directory / NAME), name])
        require(hashlib.sha256(raw).hexdigest() == report['objects'][name]['sha256'], 'member mismatch: ' + name)
    for record in report['recipes'].values():
        require('RELEASE_ARM64_BCM2837' in record['directory'] and
                '--target=arm64e-apple-ios27.0.0' in record['arguments'], 'wrong native recipe provenance')
    require(report['accelerator_audit']['kernelcache_sha256'] == builder().DONOR, 'wrong donor')
    require(report['headers'] and report['runtime_qualified'] is False, 'missing header/runtime provenance')
    return report


def prepare(a):
    # The Data-mount boot config (ios27_data_defconfig) takes the same GPU archive as the link audit config.
    selected = os.environ.get('DEFCONFIG', 'amethyst_defconfig')
    require(selected in GPU_DEFCONFIGS, 'unsupported GPU defconfig: ' + selected)
    page_bytes = GPU_DEFCONFIGS[selected]
    require(sha(a.encrypted) == pins(page_bytes)[1], 'encrypted artifact hash mismatch')
    a.inputs.mkdir(parents=True, exist_ok=False)
    tar = a.inputs / 'inputs.tar.gz'
    subprocess.run(['openssl', 'enc', '-d', '-aes-256-cbc', '-pbkdf2', '-iter', '200000',
                    '-pass', 'env:ARTIFACT_PASSPHRASE', '-in', str(a.encrypted), '-out', str(tar)], check=True)
    with tarfile.open(tar) as stream:
        stream.extractall(a.inputs, filter='data')
    validate(a.inputs / 'qualification', page_bytes)
    board = a.device / 'board.toml'
    text = board.read_text()
    config = tomllib.loads(text)
    require(config['kernel']['config_level'] == 'RELEASE', 'requires RELEASE')
    require(not any(x.startswith('sheng-gpu-power=') and x != 'sheng-gpu-power=0'
                    for x in config['payload']['kernel_args']), 'GPU runtime must remain off')
    needle = '  "build-fileset-release-reference.py --tree . --lto",'
    require(text.count(needle) == 1, 'run prepare-d94-build first')
    archives = config['kernel']['archives']
    require('build-gop-legacy-display-27.py' in archives and
            archives.index('build-gop-legacy-display-27.py') <
            archives.index('build-fileset-release-reference.py --tree . --lto'),
            'D94 GOP archive must precede the release reference and GPU stage')
    command = 'prepare-d94-gpu-link.py stage --inputs ' + str(a.inputs.resolve()) + ' --core ' + str(a.core.resolve())
    board.write_text(text.replace(needle, needle + '\n  ' + json.dumps(command) + ','))
    series = a.device / 'patches/xnu/series'
    text = series.read_text()
    require('native-d94-release-display.patch' in text and 'native-d94-release-gpu.patch' not in text, 'patch ordering')
    series.write_text(text.rstrip() + '\nnative-d94-release-gpu.patch\n')
    config = a.device / 'configs' / selected
    text = config.read_text()
    needle = 'CONFIG_XNU_EXTRA_LD_ARCHIVES="'
    require(text.count(needle) == 1, 'ambiguous archive config')
    text = text.replace(needle, needle + '-Wl,-force_load,{tree}/build/d94-gpu/' + NAME + ' ')
    # The native builder owns both force-loading the GOP archive and display hook macros.
    # Building the archive alone leaves GPUProbe/SourceStorageBootLog imports unresolved.
    display = 'CONFIG_XNU_NATIVE_LEGACY_DISPLAY=n\n'
    enabled = 'CONFIG_XNU_NATIVE_LEGACY_DISPLAY=y\n'
    require(text.count(display) + text.count(enabled) == 1, 'unexpected GPU audit display configuration')
    config.write_text(text.replace(display, enabled))
    # Preserve the platform warning flags; add only the hook macro in this disposable core.
    script = a.core / 'scripts/build-xnu-4k-baseline.sh'
    text = script.read_text()
    needle = 'EXTRA_CFLAGS="$EXTRA_CFLAGS -DXNU_BOOT_PROGRESS=$BOOT_PROGRESS"'
    require(text.count(needle) == 1, 'unknown native compile recipe')
    script.write_text(text.replace(needle, needle + '\nEXTRA_CFLAGS="$EXTRA_CFLAGS -DXNU_NATIVE_AMETHYST_GPU=1"'))
    profile = a.core / 'profiles/os/ios-27.0.1-24A446-d94ap/profile.toml'
    text = profile.read_text()
    require(text.count(', "--allow-missing"') == 1, 'unknown prelink policy')
    profile.write_text(text.replace(', "--allow-missing"', ''))


def live_page_bytes():
    # The live recipe the archive builders copy flags from (cwd is the build tree): 16K kernels carry the flag.
    record = Path('build/xnu/ios-obj/RELEASE_ARM64_BCM2837/iokit/RELEASE/IOPlatformExpert.cpo.json')
    require(record.is_file(), 'missing live recipe: ' + str(record))
    # Records spell the define as one argument or as '-D', 'XNU_ARM64_16K_PAGES=1'.
    flagged = re.search(r'"-D(?:",\s*")?XNU_ARM64_16K_PAGES=1"', record.read_text())
    return 16384 if flagged else 4096


def stage(a):
    directory = a.inputs / 'qualification'
    report = validate(directory, live_page_bytes())
    exports = Path('build/xnu/ios-obj/EXPORT_HDRS')
    drift = []
    for name, digest in report['headers'].items():
        if sha(exports / name) != digest:
            require(name in ADDITIVE_HEADERS, 'live private header drift: ' + name)
            drift.append(name)
    if drift:
        # UniXNU v2 arch patches add declarations to these headers after the objects were qualified. Accept a header
        # only if it is the qualified text with lines inserted (nothing removed or changed), and log what was added.
        with tarfile.open(directory / 'live-exported-headers.tar.gz') as stream:
            for name in drift:
                old = stream.extractfile('EXPORT_HDRS/' + name).read().decode().splitlines()
                new = (exports / name).read_text().splitlines()
                ops = difflib.SequenceMatcher(None, old, new, autojunk=False).get_opcodes()
                require(all(tag in ('equal', 'insert') for tag, *_ in ops), 'live private header changed, not extended: ' + name)
                added = [line for tag, _, _, j1, j2 in ops if tag == 'insert' for line in new[j1:j2]]
                print(f'd94-gpu-link: {name}: {len(added)} added line(s) accepted')
                for line in added:
                    print('  + ' + line)
    builder().audit_kernel(a.core, Path(os.environ['UNIXNU_KERNELCACHE']))
    source = Path('.cache/xnu-work')
    require('OSKextRegisterBoardClasses' in (source / 'libkern/c++/OSKext.cpp').read_text(), 'registration patch absent')
    out = Path('build/d94-gpu')
    out.mkdir(parents=True, exist_ok=True)
    shutil.copy2(directory / NAME, out / NAME)
    shutil.copy2(directory / 'qualification.json', out / 'input-qualification.json')


def verify(a):
    records = list(a.core.glob('out/amethyst/ios-27.0.1-24A446-d94ap/*/kernel/kernel.json'))
    require(len(records) == 1, 'expected one retained prelink output')
    record = json.loads(records[0].read_text())
    require(record.get('candidate_written') and records[0].with_suffix('.macho').is_file(), 'no shipped candidate')
    require(not any(record.get(key, {}).values() for key in ('missing', 'stubbed')), 'unresolved retained imports')
    bindings = builder().BINDINGS
    found = {x['symbol']: x for x in record.get('native_original_branches', [])}
    for name, address in bindings.items():
        if name.endswith('gMetaClassE'):
            continue
        require(name in found and int(found[name]['target'], 16) == address and found[name]['owner'],
                'retained accelerator binding absent: ' + name)
    natives = list(a.core.glob('out/**/tree/build/xnu/ios-obj/RELEASE_ARM64_BCM2837/mach.*.unstripped.noctf'))
    require(len(natives) == 1, 'expected one unstripped native kernel')
    sys_path = str(a.core / 'kits/XnuPrelink')
    import sys
    sys.path.insert(0, sys_path)
    from kc_image import Image
    absolute = Image(natives[0].read_bytes()).absolute_symbols()
    meta = '__ZN15IOAcceleratorES10gMetaClassE'
    require(absolute.get(meta) == bindings[meta], 'original metaclass binding drift')
    names = subprocess.check_output(['llvm-nm', '--defined-only', str(natives[0])], text=True)
    for name in ('_OSKextRegisterBoardClasses', '_native_adreno_accelerator_allocate',
                 '__GLOBAL__sub_I_NativeAdrenoAccelerator.cpp', '_native_legacy_display_probe',
                 '_native_legacy_display_allocate', '_native_legacy_transfer_calls'):
        require(name in names, 'native implementation absent: ' + name)
    print('PASS: full native link and retained accelerator branches; runtime/hardware unqualified')


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('mode', choices=['prepare', 'stage', 'verify', 'validate', 'run-id'])
    p.add_argument('--core', type=Path)
    p.add_argument('--device', type=Path)
    p.add_argument('--inputs', type=Path)
    p.add_argument('--encrypted', type=Path)
    a = p.parse_args()
    if a.mode == 'run-id':
        # The qualification run the kernel workflow downloads for $DEFCONFIG.
        selected = os.environ.get('DEFCONFIG', 'amethyst_defconfig')
        require(selected in GPU_DEFCONFIGS, 'unsupported GPU defconfig: ' + selected)
        print(pins(GPU_DEFCONFIGS[selected])[0])
    elif a.mode == 'validate':
        validate(a.inputs)
        print('PASS: pinned 39-member late archive, native target, donor and header provenance')
    else:
        globals()[a.mode](a)


if __name__ == '__main__':
    main()
