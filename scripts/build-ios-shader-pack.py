#!/usr/bin/env python3
"""Precompile the iOS UI's shaders for the Adreno 810 on Linux into air-cache.nmpack, which NativeMetal reads next to its executable.

Without it every process compiles every shader on first use after each RAM boot (several ms each: a dropped frame). The pack is keyed by
the compiler revision, chip, flags and shader, so an entry from another compiler is simply not found; rebuild it when
cpp/air-to-nir or the Mesa pin changes. Covered: functions without Metal function constants (241 of QuartzCore's 249; RenderBox's 65
specialized ones are not). The pack derives from Apple's shaders: never commit it.

A boot with the driver's log-shaders file lists what each process still compiled ([metal shaders] rows); --rows LOG adds those, with
their function constants, so the next pack covers them too.

  build-ios-shader-pack.py --core UNIXNU_CORE --nativemetal DIR --mesa GIT --os-root DIR --work DIR [--driver NativeAdrenoMetal] [--rows LOG]
Then: addon-trustcache.py adddir ADDON OUT addons/NativeAdrenoMetal.bundle WORK/pack   (a data file: the trust cache does not change)
Needs clang++, ninja, bison, flex, zlib. --mesa: any Mesa clone that holds the pinned commit.
"""
import argparse, concurrent.futures, json, os, re, shutil, subprocess, sys
from pathlib import Path

CHIP = '0x44010000'
SKIP = re.compile('mlx|MetalPerformanceShaders|Espresso|Morpheus|CCPortrait|_bin\\.metallib|binaryarchive|AGXMetal|GPUToolsReplay|VideoProcessors|'
                  'CMCapture|CMImaging|RawCamera|CorePhotogrammetry|AvatarKit|MTLBVH|ShaderGraph|CoreRE\\.|VFX|CoreML|Vision|ANE|BNNS|PortraitFilters|'
                  'MetalFX|GESS|Neural|H1[0-9]ISP|Camera|DeepVideoProcessing|ClothPhysics|CoreOCModules|Portrait\\.framework|MLCompute|Recon3D|Vista|'
                  '/FRC|AccelerateGPU|ACTFramework|3DGS|CinematicFraming|AppleMetalGLRenderer|AppleCVA|MXI\\.framework|ARKit|Reconstruction|Physics')
OPTIONS = ('gallium-drivers= vulkan-drivers=freedreno freedreno-kmds=msm platforms= glx=disabled egl=disabled gbm=disabled opengl=false '
           'gles1=disabled gles2=disabled llvm=disabled shared-glapi=disabled xmlconfig=disabled shader-cache=enabled tools= build-tests=false '
           'video-codecs= vulkan-layers= libunwind=disabled lmsensors=disabled valgrind=disabled expat=disabled zstd=disabled '
           'buildtype=release b_ndebug=true').split()


def run(*command, **more):
    subprocess.run([str(c) for c in command], check=True, **more)


ROW = re.compile(r'^([^|]+)\|([^|]+)\|\d+\|([0-9a-f]+)(r-?\d+)?(?:w(\d+)x(\d+)x(\d+))?(g[0-9a-f]+)?(u\d+)?(l[\d+]+)?(?:\|([0-9a-f:,]+))?$')


def shader_rows(texts):
    """The boot log's [metal shaders] rows as precompiler manifest entries, and how many shaders cannot be one. The log repeats rows; a long
    shader's row ends with ~xx and goes on in a later row that starts with +xx| (rows of other programs may lie between)."""
    entries, left = {}, set()
    for text in texts:
        rows, inside, whole, waiting = {}, False, [], {}
        for line in map(str.strip, text.splitlines()):
            if line.startswith('['):
                inside = line.startswith('[metal shaders]')
            m = re.match(r'(\d+)\|(.+)$', line) if inside else None
            if m: rows[int(m[1])] = m[2]
        for _, row in sorted(rows.items()):
            if m := re.match(r'\+([0-9a-f]{2})\|', row):
                if m[1] not in waiting: left.add(row); continue
                row = waiting.pop(m[1]) + row[m.end():]
            if m := re.search(r'~([0-9a-f]{2})$', row): waiting[m[1]] = row[:m.start()]
            else: whole.append(row)
        left.update(waiting.values())
        for row in whole:
            m = ROW.match(row)
            if not m: left.add(row); continue   # cut short by an older driver, or not a row this knows
            _, fn, flags, failed, *size, mask, ubo, linked, constants = m.groups()
            fcs = []
            for c in constants.split(',') if constants else []:
                i, kind, h = (c.split(':') + ['', ''])[:3]
                if not h or len(h) % 2: fcs = None; break
                # one byte each and following indices: several in one item
                fcs += [[int(i) + k // 2, int(kind, 16), h[k:k + 2]] for k in range(0, len(h), 2)] if int(kind, 16) < 0x100 else [[int(i), int(kind, 16), h]]
            # A global-address mask, UBO specialization or linked functions are not in the precompiler's manifest.
            if failed or mask or ubo or linked or fcs is None: left.add(row); continue
            e = {'metallib_sha256': '*', 'fn': fn, 'flags': int(flags, 16), 'fcs': fcs}
            if size[0]: e['local_size'] = [int(x) for x in size]
            entries[json.dumps(e, sort_keys=True)] = e
    return [entries[k] for k in sorted(entries)], len(left)


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    for name in ('core', 'nativemetal', 'mesa', 'os-root', 'work'):
        p.add_argument('--' + name, type=Path, required=True)
    p.add_argument('--driver', type=Path, help='the built driver: its compiler revision must match')
    p.add_argument('--rows', type=Path, action='append', default=[], help='a decoded boot log with [metal shaders] rows')
    a = p.parse_args(); core, nm, work, root = (x.resolve() for x in (a.core, a.nativemetal, a.work, a.os_root)); work.mkdir(parents=True, exist_ok=True)
    env = {k: v for k, v in os.environ.items() if not k.startswith(('IR3_', 'FD_MESA_', 'NIR_', 'MESA_SHADER_', 'TU_', 'NM_AIR_', 'NATIVE_METAL_'))}
    pins = json.loads((core / 'scripts/data/adreno-compiler-inputs.json').read_text()); mesa, host, venv, stub = (work / n for n in ('mesa', 'host', 'venv', 'stub'))
    if not (host / 'build.ninja').is_file():
        shutil.rmtree(mesa, ignore_errors=True); shutil.rmtree(host, ignore_errors=True)
        run('git', 'clone', '-q', '--no-checkout', '--shared', a.mesa.resolve(), mesa); run('git', '-C', mesa, 'checkout', '-q', '--detach', pins['mesa']['commit'])
        for patch in pins['patches']:
            run('git', '-C', mesa, 'apply', core / patch)
        run(sys.executable, '-m', 'venv', venv); run(venv / 'bin/pip', '-q', 'install', 'meson', 'mako', 'markupsafe', 'packaging', 'pyyaml', 'ply', 'setuptools')
        stub.mkdir(exist_ok=True)   # only Turnip's own shaders need glslang, and they are not built here
        (stub / 'glslangValidator').write_text('#!/bin/sh\n[ "$1" = --version ] && { echo "Glslang Version: 11:15.4.0"; exit 0; }\nexit 1\n'); (stub / 'glslangValidator').chmod(0o755)
    env['PATH'] = f'{stub}:{venv}/bin:' + env['PATH']
    if not (host / 'build.ninja').is_file():
        run(venv / 'bin/meson', 'setup', host, mesa, '--wrap-mode=nodownload', *('-D' + o for o in OPTIONS), env=env)
    text = (core / 'scripts/build-native-metal-plugin.py').read_text()
    archives = re.findall(r"'(src/[^']+\.a)'", re.search(r'^MESA_COMPILER_ARCHIVES = \((.*?)^\)', text, re.M | re.S)[1])
    run('ninja', '-C', host, '--quiet', *archives, env=env)
    air, tool = nm / 'cpp/air-to-nir', work / 'nm_air_precompile'
    include = [f'-I{d}' for d in (nm / 'schema/include', air / 'include', air / 'src')]
    for d in [mesa / s for s in ('include', 'src', 'src/compiler', 'src/compiler/nir', 'src/freedreno', 'src/freedreno/common', 'src/freedreno/ir3')] + \
             [host / s for s in ('src', 'src/compiler', 'src/compiler/nir', 'src/freedreno/ir3', 'src/freedreno/isa')]:
        include += ['-isystem', str(d)]
    run('clang++', '-std=c++20', '-O3', '-DNDEBUG', '-DHAVE_FUNC_ATTRIBUTE_PACKED=1', '-DNM_AIR_HAS_MESA=1', '-DUTIL_ARCH_LITTLE_ENDIAN=1', '-DUTIL_ARCH_BIG_ENDIAN=0',
        '-DHAVE_PTHREAD=1', '-DHAVE_TIMESPEC_GET=1', '-DHAVE_STRUCT_TIMESPEC=1', *include, *sorted((air / 'src').glob('*.cpp')), air / 'tools/nm_air_precompile.cpp',
        '-Wl,--start-group', *(host / x for x in archives), '-Wl,--end-group', '-lpthread', '-lz', '-lm', '-ldl', '-o', tool, env=env)
    if a.driver:
        revisions = lambda f: set(re.findall(rb'air-to-nir-v\d+[\w.+-]*mesa-[0-9a-f]{40}', f.read_bytes()))
        if not revisions(tool) or revisions(tool) != revisions(a.driver):
            raise SystemExit('the driver was built from another shader compiler: its lookups would all miss')
    cache = work / 'cache'; shutil.rmtree(cache, ignore_errors=True); cache.mkdir()
    found = subprocess.run(['find', root, '-type', 'f', '-name', '*.metallib'], check=True, capture_output=True, text=True).stdout.splitlines()
    libraries = sorted(f for f in map(Path, found) if not SKIP.search(str(f.relative_to(root))))
    extra = []
    if a.rows:
        entries, left = shader_rows([f.read_text(errors='replace') for f in a.rows])
        print(f'{len(entries)} shaders from the boot log, {left} rows that cannot be precompiled')
        if entries:
            (work / 'rows.json').write_text(json.dumps({'entries': entries})); extra = ['--fc-manifest', work / 'rows.json']

    def compile_one(f):
        try:
            r = subprocess.run([tool, f, '--cache-dir', cache, '--fs-desc-set-1', '--chip', CHIP, *extra], capture_output=True, text=True, env=env, timeout=60)
        except subprocess.TimeoutExpired:
            return f, 'timed out: what it finished is kept'
        return f, None if r.returncode == 0 else f'exit {r.returncode}'
    with concurrent.futures.ThreadPoolExecutor(max(2, (os.cpu_count() or 4) - 2)) as pool:
        for f, problem in pool.map(compile_one, libraries):
            if problem: print(f'  {f.relative_to(root)}: {problem}')
    (work / 'pack').mkdir(exist_ok=True)
    run(sys.executable, '-P', air / 'tools/pack_air_cache.py', '--stage-dir', cache, '--out', work / 'pack/air-cache.nmpack')


if __name__ == '__main__':
    main()
