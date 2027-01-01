#!/usr/bin/env python3
"""Host checks for the CommCenter bridge's kernel side (package/modem/bridge/AmethystBaseband.cpp).

tests/bridge_flow.cpp stands in for the modem driver and for the kernel around the bridge: the switch, amethyst_modem_register, the
modem's service announcements and data, IOService, IOLock.  It is built with ASan and UBSan and run in its six modes:
  0 the switch is absent: nothing happens, no thread, nothing registered
  1 normal: the worker waits for the modem, registers, publishes the 22 services, and ABM's user clients drive a QMUX channel
    (a CTL GetClientId, a QMI request out to the modem, the answer back), the pbl/sahara hand-off and the data port sequence
  2 the modem never comes up: state -4, nothing registered
  3 the modem driver refuses the client: state -2
  4 OSKextRegisterBoardClasses refuses: state -2
  5 no resource service: the static init publishes nothing and says -3

This is the stand-in for the kernel build on a plain Linux PC: check-amethyst-bridge-host.py --tree runs the same file through the
recorded xnu recipes on a macOS tree."""
import argparse
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
BRIDGE = ROOT / 'package/modem/bridge'
SAN = ['-g', '-O1', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined', '-fno-sanitize-recover=all']
ap = argparse.ArgumentParser()
ap.add_argument('--modem', type=Path, default=ROOT / 'package/modem')
args = ap.parse_args()
args.modem = args.modem.resolve()

with tempfile.TemporaryDirectory() as tmp:
    flow = Path(tmp) / 'flow'
    subprocess.run(['clang++', '-std=c++17', *SAN, '-Wno-unused-parameter', '-Wno-format', '-I', BRIDGE / 'tests/stub', '-I', BRIDGE,
                    '-I', args.modem, BRIDGE / 'AmethystBaseband.cpp', BRIDGE / 'tests/bridge_flow.cpp', '-o', flow, '-lpthread'], check=True)
    for mode in '012345':
        r = subprocess.run([flow, mode], timeout=120, capture_output=True, text=True)
        print(r.stdout + r.stderr, end='')
        if r.returncode or f'PASS bridge_flow {mode}' not in r.stdout:
            raise SystemExit(f'flow mode {mode} failed')
print('PASS: bridge flow host checks')
