#!/usr/bin/env python3
"""Pointer signing of a Linux-built kernel against a Mac-built one. usage: check-ptrauth.py MAC PC
Fails on a call whose pointer was signed with another code just before it, on a code only the PC kernel signs or calls with, and on block
descriptors (0xc0bb) left unsigned."""
import pickle, re, subprocess, sys, tempfile
from pathlib import Path
H = Path(__file__).resolve().parent
mac, pc = sys.argv[1:]
tmp = tempfile.TemporaryDirectory()
run = lambda s, *k: subprocess.Popen([sys.executable, str(H / s), *k], stdout=subprocess.PIPE, text=True)
jobs = [run('scan.py', mac), run('scan.py', pc), run('hist2.py', mac, tmp.name + '/mac'), run('hist2.py', pc, tmp.name + '/pc')]
out = [j.communicate()[0] for j in jobs]
assert not any(j.returncode for j in jobs)
bad = []
wrong = [l for l in out[1].splitlines() if re.match(r'0x\w+ \S+ 0x\w+ 0x\w+$', l) and len(set(l.split()[-2:])) == 2]
if wrong: bad.append(f'signed with one code, called with another: {out[1].splitlines()[0]}\n  ' + '\n  '.join(wrong[:5]))
A, B = [pickle.load(open(f'{tmp.name}/{k}', 'rb'))[0] for k in ('mac', 'pc')]
code = lambda R: {k[1] for k in R if k[1] != 'reg' and (isinstance(k[1], tuple) or k[1] >= 0x1000)}
# IODataQueue::enqueue and ::getMemoryDescriptor, first called by drivers/QcomIris/kernel/VtParavirt.cpp: equal to the compiler's hash of their names.
# 64144, 6108, 31248: IOAESAccelerator::performAES (both) and ::isKeySupported, called by NativeAES's start test; equal to slots 169 to 171 of
# Apple's own IOAESAccelerator vtable in the D94 kernelcache fa07057b (0xfffffff00827b820).
REVIEWED = {('b', 37148), ('b', 5998), ('b', 64144), ('b', 6108), ('b', 31248)}
new = code(B) - code(A) - REVIEWED
if new: bad.append(f'{len(new)} codes the Mac kernel never uses: ' + ', '.join(sorted({n for k, L in B.items() if k[1] in new for n in L})[:6]))
blocks = [len(R.get(('pacda', ('b', 0xc0bb)), [])) for R in (A, B)]
if blocks[1] < blocks[0] * .8: bad.append(f'block descriptors signed: Mac {blocks[0]}, PC {blocks[1]}')
print(f'codes: Mac {len(code(A))}, PC {len(code(B))}; Mac only: {sorted(map(str, code(A) - code(B)))}; blocks {blocks}')
print('\n'.join('FAIL ' + b for b in bad) or 'PASS'); sys.exit(bool(bad))
