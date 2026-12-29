#!/usr/bin/env python3
"""Old and new AppleKeyStoreState side by side on the host, as on the phone (iOS defaults, no passcode mode).

usage: test-keystore-compat.py OLD_DIR NEW_DIR    (component directories; NEW_DIR has upstream's test_closed_boundary.py; CXX=clang++)
Saved keychain items were wrapped by the old code: each version must open what the other wrapped, and every selector the old one
answered must give the same result and bytes. Prints the selectors whose answer changed; only the expected ones may."""
import os, subprocess, sys, tempfile
from pathlib import Path

old, new = (Path(p).resolve() for p in sys.argv[1:3])
EXPECTED = {31, 43, 57}     # were refused: settings, reference keys, remote peer state
MAIN = r'''
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <vector>
#include "test_state.h"
#include "NativeKeyStoreEvents.cpp"
static void hex(const uint8_t *p, size_t n) {for (size_t i = 0; i < n; ++i) printf("%02x", p[i]);}
int main(int argc, char **argv) {
    auto *device = static_cast<AppleKeyStore *>(native_keyevents_allocate());
    if (!device->start(nullptr)) return 2;
    IOUserClient *client = nullptr;
    if (device->newUserClient(nullptr, nullptr, 0, nullptr, &client) || !client) return 3;
    uint8_t out[1024];
    if (argc == 2) {        // open a blob
        std::vector<uint8_t> blob;
        for (const char *p = argv[1]; *p; p += 2) {char b[3] = {p[0], p[1], 0}; blob.push_back((uint8_t)strtoul(b, nullptr, 16));}
        uint64_t in[2] = {0, 6};
        IOExternalMethodArguments a{in, 2, nullptr, 0, out, sizeof out, nullptr, 0, blob.data(), (uint32_t)blob.size()};
        const int rc = client->externalMethod(11, &a);
        printf("%x ", rc); if (!rc) hex(out, a.structureOutputSize); puts("");
        return 0;
    }
    for (size_t n : {1u, 8u, 16u, 31u, 32u, 33u, 40u, 64u, 72u, 255u, 256u, 257u}) {
        uint8_t key[300]; for (size_t i = 0; i < sizeof key; ++i) key[i] = (uint8_t)(i * 37 + n);
        uint64_t in[2] = {0, 6}, cls = 0;
        IOExternalMethodArguments a{in, 2, &cls, 1, out, sizeof out, nullptr, 0, key, (uint32_t)n};
        const int rc = client->externalMethod(10, &a);
        printf("wrap %zu %x %llu ", n, rc, (unsigned long long)cls); if (!rc) hex(out, a.structureOutputSize); puts("");
    }
    for (uint32_t sel = 0; sel < 200; ++sel) for (int64_t bag : {0ll, -1ll, -3ll, -6ll, -501ll}) for (unsigned ins = 0; ins < 6; ++ins)
        for (unsigned outs = 0; outs < 3; ++outs) for (unsigned room : {0u, 16u, 256u}) {
        if (sel == 10 || sel == 11) continue;
        uint64_t in[6] = {(uint64_t)bag, 0, 0, 0, 0, 0}, so[3] = {7, 7, 7};
        memset(out, 0, sizeof out);
        IOExternalMethodArguments a{in, ins, outs ? so : nullptr, outs, room ? out : nullptr, room};
        const int rc = client->externalMethod(sel, &a);
        printf("%u bag=%lld in=%u out=%u room=%u: %x", sel, (long long)bag, ins, outs, room, rc);
        if (!rc) {printf(" n=%u", a.scalarOutputCount); for (unsigned i = 0; i < outs && i < a.scalarOutputCount; ++i) printf(" %llu", (unsigned long long)so[i]);
                  if (room) {printf(" s=%u ", a.structureOutputSize); hex(out, a.structureOutputSize < room ? a.structureOutputSize : 0);}}
        puts("");
    }
}
'''
with tempfile.TemporaryDirectory() as d:
    work = Path(d)
    # Upstream's test writes its IOKit test double first: run that part only, with its compiler and program calls left out.
    class Kept:
        def __init__(self, *a, **k): pass
        def __enter__(self): return str(work)
        def __exit__(self, *a): return False
    source = (new / 'test_closed_boundary.py').read_text().replace('tempfile.TemporaryDirectory()', 'Kept()')
    source = source.replace('subprocess.run(', '(lambda *a, **k: None)(').replace('print("PASS', '("PASS')
    exec(compile(source, 'test_closed_boundary.py', 'exec'), {'__file__': str(new / 'test_closed_boundary.py'), '__name__': 'double', 'Kept': Kept})
    (work / 'main.cpp').write_text(MAIN)
    def build(name, root):
        out = work / name
        subprocess.run([os.environ.get('CXX', 'clang++'), '-std=c++17', '-O1', '-w', '-Dweak_import=weak', '-DNATIVE_AKS_HOST_TEST=1', '-DXNU_TARGET_OS_OSX=0',
                        '-fsanitize=address,undefined', '-fno-sanitize-recover=all', '-I', str(work), '-I', str(root), str(work / 'main.cpp'),
                        str(work / 'callbacks_minimal.cpp'), '-o', str(out)], check=True)
        return lambda *a: subprocess.run([str(out), *a], check=True, capture_output=True, text=True,
                                         env={**os.environ, 'ASAN_OPTIONS': 'detect_leaks=0'}).stdout.splitlines()
    run_old, run_new = build('old', old), build('new', new)
    try: a, b = run_old(), run_new()
    except subprocess.CalledProcessError as e: sys.exit(e.stderr[:1500])
    assert len(a) == len(b)
    changed = {}
    for x, y in zip(a, b):
        if x != y: changed.setdefault(x.split()[0], []).append((x, y))
    wraps = [(x, y) for x, y in zip(a, b) if x.startswith('wrap ') and x.split()[2] == '0']
    opened = 0
    for x, y in wraps:
        assert x == y, ('wrap format changed', x, y)
        n, blob = int(x.split()[1]), x.split()[-1]
        key = ''.join('%02x' % ((i * 37 + n) & 255) for i in range(n))
        assert run_new(blob) == ['0 ' + key] and run_old(blob) == ['0 ' + key], n
        opened += 1
        bad = blob[:-1] + ('0' if blob[-1] != '0' else '1')
        assert run_new(bad)[0].split()[0] == run_old(bad)[0].split()[0] != '0'
    for sel, rows in sorted(changed.items(), key=lambda r: r[0]):
        print('changed selector', sel, 'x', len(rows), '| old:', rows[-1][0][:110], '| new:', rows[-1][1][:150])
    unexpected = {s for s in changed if not s.isdigit() or int(s) not in EXPECTED}
    assert opened >= 10
    print('wrapped keys opened both ways:', opened, '| calls compared:', len(a))
    if unexpected: sys.exit('FAIL: unexpected change in ' + ', '.join(sorted(unexpected)))
    print('PASS')
