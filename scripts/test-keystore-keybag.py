#!/usr/bin/env python3
"""Host check: package/KeyStoreProbe.cpp's passcode mode stays safe at its edges.

Checks three things the code has to get right without a phone:

  - native_aks_passcode_reset() answers a tri-state (-1 unknown, 0 no, 1 yes), like the
    component's other weak callbacks: the AppleKeyStoreState service reads the passcode-reset
    boot argument only when it returns -1, so a switch that is off must not mask it with 0;
  - the keybag and write locks are allocated independently at service start (one alloc failing
    must not leave the other in place, and the keybag lock must not depend on the write lock);
  - aks_data_ready() reads the Data stage with an acquire load before the device number, so the
    device is never read from a stage that has not been published.

No compiler, no kernel, no phone: source assertions on the board's copy of the probe.
"""
import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
src = (ROOT / 'package/KeyStoreProbe.cpp').read_text()

# --- the passcode-reset callback is tri-state ------------------------------------------------
reset = re.search(r'int native_aks_passcode_reset\(void\) \{(.*?)\n\}', src, re.S)
assert reset, 'native_aks_passcode_reset is gone'
body = reset.group(1)
assert 'amethyst-keybag-reset' in body
assert 'return -1' in body, 'a reset switch that is off must answer -1 (unknown), not 0'
# The component treats mode >= 0 as its answer and falls back to passcode-reset only at -1.
# The switch is a strict on/off: 1 when set; -1 otherwise (see the comment on the function).
assert 'cached = aks_switch("amethyst-keybag-reset")' in body
assert 'return cached' in body

# --- locks: allocated independently, both or neither ----------------------------------------
lock_alloc = src[src.index('native_aks_keybag_enabled() > 0) {'):]
lock_alloc = lock_alloc[:lock_alloc.index('native_keyevents_stage = 2;')]
assert lock_alloc.count('IOLockAlloc()') == 2, lock_alloc
order = [m.start() for m in re.finditer(r'IOLockAlloc\(\)', lock_alloc)]
assert 'aks_keybag_lock_ptr' in lock_alloc[order[0]:order[0] + 60], 'keybag lock is allocated first'
assert 'aks_write_lock' in lock_alloc[order[1]:order[1] + 60]
assert 'if (!aks_write_lock)' in lock_alloc, 'a failed write lock must release the keybag lock'
assert 'IOLockFree(aks_keybag_lock_ptr)' in lock_alloc
# The old single expression that cascaded the first alloc into the second must be gone.
assert '(aks_write_lock = IOLockAlloc())) aks_keybag_lock_ptr' not in src

# --- aks_data_ready orders the stage before the device ----------------------------------------
data = re.search(r'static bool aks_data_ready\(void\) \{(.*?)\n\}', src, re.S)
assert data, 'aks_data_ready is gone'
body = data.group(1)
stage = body.index('__atomic_load_n(&native_owner_data_stage')
device = body.index('__atomic_load_n(&native_owner_data_device')
assert stage < device, 'the stage must be read before the device'
assert 'NODEV' in body[device:]
assert body.count('__ATOMIC_ACQUIRE') >= 2

print('PASS: KeyStoreProbe passcode-mode edges: tri-state reset, independent locks, ordered Data readiness')
