#!/usr/bin/env python3
"""Host tests of amethyst's Bluetooth (no hardware): the component's own two suites, then package/bluetooth/tests/bt_host.c, all with ASan and UBSan."""
import subprocess, sys
from pathlib import Path
root = Path(__file__).resolve().parents[1]
qbt, kit, out = root / 'drivers/QcaBluetooth', root / 'package/bluetooth', root / 'out/bt-host'
out.mkdir(parents=True, exist_ok=True)
for name in ('test-runtime.py', 'test-geni.py'):
    subprocess.run([sys.executable, qbt / 'tools' / name], check=True)
sources = [qbt / 'src/qbt_core.c', qbt / 'src/qbt_linux.c', qbt / 'src/qbt_geni.c', qbt / 'out/linux/btqca.c', kit / 'AmethystBtUart.c', kit / 'tests/bt_host.c']
subprocess.run(['clang', '-std=gnu11', '-O1', '-g', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter', '-Wno-sign-compare', '-DQBT_SOC_TYPE=QCA_WCN6750',
                '-fsanitize=address,undefined', '-fno-sanitize-recover=all', *('-I' + str(d) for d in (qbt / 'include', qbt / 'src', qbt / 'shim', qbt / 'out/linux', kit)),
                *map(str, sources), '-o', str(out / 'bt_host')], check=True)
subprocess.run([out / 'bt_host'], check=True)
