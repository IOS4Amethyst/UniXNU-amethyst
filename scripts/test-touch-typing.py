#!/usr/bin/env python3
"""Host checks of the iOS 27 touch detector (package/touch/GoodixBerlinDiff.h): the general detector check
(scripts/log/check-goodix-diff.c), the typing check (scripts/touch-typing-check.c), the pinch check and the typing simulation
(scripts/touch-typing-sim.c), all built against package/touch.

check-goodix-diff.c is copied into a temporary directory first: a quoted include searches the source file's own directory
before -I, so building it in place would test the older copy in scripts/log instead."""
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
TOUCH = ROOT / 'package/touch'
CHECKS = (ROOT / 'scripts/log/check-goodix-diff.c', ROOT / 'scripts/touch-typing-check.c', ROOT / 'scripts/touch-pinch-check.c',
          ROOT / 'scripts/touch-typing-sim.c', ROOT / 'scripts/touch-pace-check.c')


def main() -> int:
    cc = os.environ.get('CC') or shutil.which('cc') or shutil.which('clang') or shutil.which('gcc')
    if not cc:
        print('SKIP: no C compiler')
        return 0
    failed = 0
    with tempfile.TemporaryDirectory() as tmp:
        for check in CHECKS:
            source = Path(tmp) / check.name
            shutil.copyfile(check, source)
            binary = Path(tmp) / check.stem
            subprocess.run([cc, '-std=c11', '-Wall', '-Wextra', '-Werror', '-O2', f'-I{TOUCH}', '-o', str(binary), str(source), '-lm'],
                           check=True)
            result = subprocess.run([str(binary)], capture_output=True, text=True)
            sys.stdout.write(result.stdout)
            failed |= result.returncode != 0
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main())
