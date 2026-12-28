"""usage: check-member-pointers.py MAC_KERNEL PC_KERNEL
OSMemberFunctionCast must resolve a virtual method through the object's vtable, as Apple clang does. Clang without __builtin_load_member_function_pointer
hands _ptmf2ptf a dispatch thunk instead: calls work, but comparing two results no longer tells whether a driver overrides the method (gpu42-16kaud6*:
the display was never told it had power). Every virtual method passed that way needs its thunk, so the PC
kernel fails when it has a thunk the Mac one lacks. Extra _ptmf2ptf calls without one are for non-virtual methods, where the result is the same: listed only."""
import array, bisect, collections, importlib.util, subprocess, sys, json, tempfile, os
if len(sys.argv) == 4 and sys.argv[1] == '--one':
    f = sys.argv[2]; out = sys.argv[3]; sys.argv = ['x', f]; sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    import sym
    A = [a for a, _ in sym.S]; P = {a for a, n in sym.S if n == '__ZN15OSMetaClassBase9_ptmf2ptfEPKS_MS_FvvE'}
    assert P, 'no _ptmf2ptf symbol'
    seg = max((s for s in sym.segs if 0xfffffff00ab00000 <= s[0] < 0xfffffff00b400000), key=lambda s: s[3]); va = seg[0]
    w = array.array('I', sym.b[seg[2]:seg[2] + seg[3] // 4 * 4]); calls = collections.Counter()
    for i, x in enumerate(w):
        if x >> 26 in (5, 0x25):
            d = x & 0x3ffffff; d -= (d >> 25) << 26
            if va + 4 * (i + d) in P: calls[sym.S[bisect.bisect_right(A, va + 4 * i) - 1][1]] += 1
    json.dump({'calls': calls, 'thunks': sorted({n for _, n in sym.S if n.endswith('_vfpthunk_')}), 'words': len(w)}, open(out, 'w')); sys.exit()
with tempfile.TemporaryDirectory() as t:
    R = []
    P = [subprocess.Popen([sys.executable, '-P', __file__, '--one', k, f'{t}/{i}']) for i, k in enumerate(sys.argv[1:3])]
    if any(p.wait() for p in P): sys.exit('FAIL: could not read a kernel')
    a, b = (json.load(open(f'{t}/{i}')) for i in (0, 1))
print('calls of _ptmf2ptf: mac', sum(a['calls'].values()), 'in', len(a['calls']), '| pc', sum(b['calls'].values()), 'in', len(b['calls'])); print('thunks: mac', len(a['thunks']), '| pc', len(b['thunks']))
extra = sorted(n for n in b['calls'] if n not in a['calls']); more = sorted(set(b['thunks']) - set(a['thunks']))
for n in extra[:3]: print('  (non-virtual) only pc calls it from', n[:110])
for n in more[:40]: print('  only pc has', n[:110])
bad = more; print('FAIL' if bad else 'PASS'); sys.exit(bool(bad))
