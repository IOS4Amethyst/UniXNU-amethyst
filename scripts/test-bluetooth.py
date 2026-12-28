#!/usr/bin/env python3
"""Host tests of amethyst's Bluetooth (no hardware): the component's own two suites, then package/bluetooth/tests/bt_host.c and
bt_transport.c (the UART.SK front end over stand-ins for the kernel, tests/xnu/stub.h), all with ASan and UBSan."""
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
# qbt_transport.c includes kernel headers by name: each becomes an empty file, and the test includes stub.h first.
stubs = out / 'xnu'
for line in (qbt / 'src/qbt_transport.c').read_text().splitlines():
    if line.startswith('#include <'):
        header = stubs / line.split('<')[1].split('>')[0]
        header.parent.mkdir(parents=True, exist_ok=True)
        header.write_text('')
subprocess.run(['clang', '-std=gnu11', '-O1', '-g', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter', '-fsanitize=address,undefined',
                '-fno-sanitize-recover=all', '-I' + str(kit / 'tests/xnu'), '-I' + str(qbt / 'include'), '-I' + str(stubs),
                str(kit / 'tests/bt_transport.c'), '-o', str(out / 'bt_transport')], check=True)
subprocess.run([out / 'bt_transport'], check=True)
