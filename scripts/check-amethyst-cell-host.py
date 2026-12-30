#!/usr/bin/env python3
"""Host checks for the read-only modem questions (package/modem/cell).

Usage: check-amethyst-cell-host.py [--modem DIR with AmethystModem.h, default package/modem] [--tree BUILT_XNU_TREE for -fsyntax-only]"""
import argparse
import json
import re
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
CELL = ROOT / 'package/modem/cell'
SAN = ['-g', '-O1', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined', '-fno-sanitize-recover=all']
ap = argparse.ArgumentParser()
ap.add_argument('--modem', type=Path, default=ROOT / 'package/modem')
ap.add_argument('--tree', type=Path)
args = ap.parse_args()
args.modem = args.modem.resolve()

code = {p: re.sub(r'//.*|/\*.*?\*/', '', p.read_text(), flags=re.S if p.suffix == '.h' else 0) for p in CELL.glob('*.*')}
for path, text in code.items():
    found = re.search(r'vnode_|vn_rdwr|VNOP_|IOStorage|IOMedia|native_ufs|rmtfs|printf|IOLog|os_log|modemst|persist', text)
    if found:
        raise SystemExit(f'{path.name}: storage or free text output: {found.group(0)}')
assert (CELL / 'AmethystCell.cpp').read_text().count('amethyst_modem_send(') == 1


def host(out, core):
    subprocess.run(['clang', '-std=gnu11', *SAN, '-I', CELL, core, CELL / 'tests/cell_host.c', '-o', out], check=True)
    return subprocess.run([out], timeout=120, capture_output=True, text=True)


with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)
    result = host(tmp / 'core', CELL / 'CellQuery.c')
    print(result.stdout + result.stderr, end='')
    result.check_returncode()
    source = (CELL / 'CellQuery.c').read_text()
    mutants = [('{CellDms, 2, 0x2d}', '{CellDms, 2, 0x2e}'), ('|| u16(body + 5)) return 0', ') return 0'), ('n - at < aid + 7', 'n - at < aid'),
               ('!(q->online && !q->mode) && ', 'q->mode && '), ('!(q->online && !q->mode) && ', ''), ('at += aid;', ''), ('++q->rounds >= CELL_ROUNDS', '0'),
               ('u16(p + at + 1) > n - at - 3', '0'), ('u16(body + 1) != q->transaction || ', ''), ('s16(v + 2)', 's16(v)'),
               ('!q->mode || ++q->settling', '++q->settling'), ('++q->settling > CELL_SETTLE_LIMIT', '0'), ('q->settling = 0;', '')]
    for old, new in mutants:
        assert source.count(old) == 1, old
        (tmp / 'CellQuery.c').write_text(source.replace(old, new))
        if host(tmp / 'mutant', tmp / 'CellQuery.c').returncode == 0:
            raise SystemExit(f'not caught: {old} -> {new}')
    print(f'PASS {len(mutants)} mutants caught')

    # the mobile data test: the same way, its mutants in parallel
    def data(item):
        index, (old, new) = item
        source = (CELL / 'CellData.c').read_text()
        if old:
            assert source.count(old) == 1, old
            source = source.replace(old, new)
        core, out = tmp / f'data{index}.c', tmp / f'data{index}'
        core.write_text(source)
        subprocess.run(['clang', '-std=gnu11', *SAN, '-I', CELL, core, CELL / 'tests/data_host.c', '-o', out], check=True)
        return subprocess.run([out], timeout=60, capture_output=True, text=True)

    result = data((0, ('', '')))
    print(result.stdout + result.stderr, end='')
    result.check_returncode()
    mutants = [('now - t->step_at >= 3000', '1'), ('&& !t->activated', ''), ('t->pin == 1 || t->pin == 4', 't->pin == 4'), ('n16(p + 2) == n', '1'),
               ('!memcmp(p + 12, t->dns, 4)', '1'), ('mux != DATA_MUX', 'mux > 9'), ('v[0] == 1 && v[2] == 1', 'v[0]'), ('home && *home == 1', '1'), ('home && *home == 1', '!home || *home == 1'), ('home && *home == 1', 'home && *home'), ('++t->apn < Apns', '0'),
               ('t->step == DsStart || t->step == DsActivate || ', ''), ('t->handle && t->link && t->step != DsStop', '0'), ('v[3 - i]', 'v[i]'),
               ('if (n - at < length + 7u) return;', ''), ('n - at < 3 || u16(p + at + 1) > n - at - 3', '0'), ('2, 0, 0, 0, 18, 0, 0, 0}', '18, 0, 0, 0, 2, 0, 0, 0}'),
               ('t->prepared ? DsStart : DsPort', 'DsPort'), ('.up = t->prepared = 0', '.up = 0'), ('t->state == DataFailPin) return 0', '0) return 0'),
               ('if (!t->hold || !t->link', 'if (!t->link'), ('if (t->release) go(t, now, DsStop);', ''), ('t->release && !t->handle && t->step < DsStart', '0'),
               ('if (t->state == DataFailRefused) t->apn = 0;', '')]
    with ThreadPoolExecutor(12) as pool:
        for (old, new), r in zip(mutants, pool.map(data, enumerate(mutants, 1))):
            if r.returncode == 0:
                raise SystemExit(f'not caught: {old} -> {new}')
    print(f'PASS {len(mutants)} data mutants caught')

    # the network behind iOS's interface: DHCP, ARP, the limit, when to connect
    def net(item):
        index, (old, new) = item
        source = (CELL / 'CellNet.c').read_text()
        if old:
            assert source.count(old) == 1, old
            source = source.replace(old, new)
        core, out = tmp / f'net{index}.c', tmp / f'net{index}'
        core.write_text(source)
        subprocess.run(['clang', '-std=gnu11', *SAN, *(['-w'] if old else []), '-I', CELL, core, CELL / 'tests/net_host.c', '-o', out], check=True)
        return subprocess.run([out], timeout=60, capture_output=True, text=True)

    result = net((0, ('', '')))
    print(result.stdout + result.stderr, end='')
    result.check_returncode()
    mutants = [('target == me || ', ''), ('(target & mask) != (me & mask)', '0'), ('|| b[at + 1] > bytes - at - 2', ''), ('bytes < 240 || ', ''),
               ('type == 3 && wanted != n32(n->address)', '0'), ('server && server != n32(n->router)', '0'), ('two ? 8 : 4', '8'), ('total > bytes - 14 || ', ''),
               ('total > n->mtu', '0'), ('memcmp(ip + 12, n->address, 4) || !to', '!to'), ('ip[16] >= 224 || ', ''), ('*ip_bytes = total;', '*ip_bytes = bytes - 14;'),
               ('    if (cell_net_full(n)) return CellNetDrop;\n', ''), ('n->used += bytes;', ''), ('n->used += total;', ''), ('memcmp(ip + 16, n->address, 4)', '0'),
               ('!n32(dns) || cell_net_full(n)', '!n32(dns)'), ('(me & host) == 1 ? base + 2 : base + 1', 'base + 1'), ('return !full && ', 'return '),
               ('if (wifi || !p->seen)', 'if (!p->seen)'), ('if (state == DataFailPin) return 0;', ''), ('p->fails < 4 ? p->fails : 4', '0'),
               ('if (now - p->wifi_at > 0x40000000u) p->wifi_at = now - 0x40000000u;', ''), ('length > total - head', '0')]
    with ThreadPoolExecutor(12) as pool:
        alive = [f'{old} -> {new}' for (old, new), r in zip(mutants, pool.map(net, enumerate(mutants, 1))) if r.returncode == 0]
    if alive:
        raise SystemExit('not caught:\n' + '\n'.join(alive))
    print(f'PASS {len(mutants)} network mutants caught')

    subprocess.run(['clang', '-c', '-std=gnu11', *SAN, '-I', CELL, CELL / 'CellQuery.c', '-o', tmp / 'q.o'], check=True)
    subprocess.run(['clang++', '-std=c++17', *SAN, '-I', CELL / 'tests/stub', '-I', CELL, '-I', args.modem, CELL / 'AmethystCell.cpp',
                    CELL / 'tests/cell_flow.cpp', tmp / 'q.o', '-o', tmp / 'flow'], check=True)
    for mode in '012345':
        subprocess.run([tmp / 'flow', mode], check=True, timeout=60)

if args.tree:
    objects = args.tree / 'build/xnu/ios-obj'
    hits = {n: next(objects.glob(f'**/{d}/RELEASE*/{n}'), None) for d, n in (('iokit', 'IOPlatformExpert.cpo.json'), ('osfmk', 'startup.o.json'))}
    for (name, recipe), src in ((h, s) for h, pair in zip(hits.items(), (('AmethystCell.cpp', 'AmethystData.cpp', 'AmethystCellNet.cpp'), ('CellQuery.c', 'CellData.c', 'CellNet.c'))) for s in pair):
        r = json.loads(recipe.read_text().strip().rstrip(','))
        cmd, skip = [], False
        for i, a in enumerate(r['arguments']):
            if skip:
                skip = False
            elif a in ('-o', '-MF', '-MT', '-MJ') or a == '-Xclang' and r['arguments'][i + 1].startswith('-W'):
                skip = True
            elif not a.startswith(('-W', '-MD', '-MMD', '-MP')):
                cmd.append(str(CELL / src) if a == r['file'] else a)
        cmd += ['-fsyntax-only', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter', '-Wno-unnecessary-virtual-specifier', '-Wno-c99-designator',
                '-Wno-reorder-init-list', '-Wno-deprecated-enum-enum-conversion', '-Wno-unused-command-line-argument',
                *(a for a in r['arguments'] if a.startswith('-Wno-')), '-I', str(CELL), '-I', str(args.modem), '-I', str(args.modem / 'ipa')]
        if subprocess.run(cmd, cwd=r['directory']).returncode:
            raise SystemExit(f'syntax: {src}')
        print('PASS syntax', src)
print('PASS: cell host checks')
