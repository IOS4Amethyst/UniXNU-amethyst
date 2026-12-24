#!/usr/bin/env python3
"""Host checks for amethyst's video path: package/video (step order, SMMU streams) and drivers/QcomIris (its own tools/check.sh: HFI, core,
sessions, hostile firmware, SM7635 clocks, the first-picture walk), all with ASan and UBSan.

ARM_SMMU_4K_DIR names an ArmSmmu4K checkout for the driver's tests; --quick leaves the driver out.
"""
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
VIDEO = ROOT / 'package/video'
with tempfile.TemporaryDirectory() as out:
    binary = Path(out) / 'video_host'
    subprocess.run(['clang', '-std=gnu11', '-O1', '-g', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined', '-I', VIDEO,
                    VIDEO / 'AmethystVideoStage.c', VIDEO / 'AmethystVideoSmmu.c', VIDEO / 'tests/video_host.c', '-o', binary], check=True)
    subprocess.run([binary], check=True)
if '--quick' not in sys.argv[1:]:
    subprocess.run(['sh', ROOT / 'drivers/QcomIris/tools/check.sh'], check=True)
