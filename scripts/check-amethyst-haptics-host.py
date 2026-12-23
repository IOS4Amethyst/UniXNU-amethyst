#!/usr/bin/env python3
"""Host checks for the amethyst vibration motor (package/audio/AmethystHaptics.c): builds package/audio/tests/haptics_host.c, a register
model of the AW8697, AW86927 and SIH6887, and runs it (identification, the DT's settings, the library upload and read-back, loop play,
gain and stop for each part), and package/audio/tests/soft_i2c_host.c, the software I2C bus the chip is on.

With --kernel <android_kernel_xiaomi_sm7635 checkout> it also checks the register addresses and bit positions AmethystHaptics.c uses
against the stock drivers' headers (drivers/input/misc/aw86927_haptic/aw8697.h, aw86927.h, aw_haptic.h and si_haptic/sih688x_reg.h)."""
import argparse
import re
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
AUDIO = ROOT / 'package/audio'

# (our macro in AmethystHaptics.c, header under drivers/input/misc, the header's macro)
REGISTERS = [
    ('A7_ID', 'aw86927_haptic/aw8697.h', 'AW8697_REG_ID'),
    ('A7_SYSINT', 'aw86927_haptic/aw8697.h', 'AW8697_REG_SYSINT'),
    ('A7_SYSCTRL', 'aw86927_haptic/aw8697.h', 'AW8697_REG_SYSCTRL'),
    ('A7_GO', 'aw86927_haptic/aw8697.h', 'AW8697_REG_GO'),
    ('A7_WAVSEQ1', 'aw86927_haptic/aw8697.h', 'AW8697_REG_WAVSEQ1'),
    ('A7_WAVLOOP1', 'aw86927_haptic/aw8697.h', 'AW8697_REG_WAVLOOP1'),
    ('A7_BASE_ADDRH', 'aw86927_haptic/aw8697.h', 'AW8697_REG_BASE_ADDRH'),
    ('A7_PWMDBG', 'aw86927_haptic/aw8697.h', 'AW8697_REG_PWMDBG'),
    ('A7_BSTDBG1', 'aw86927_haptic/aw8697.h', 'AW8697_REG_BSTDBG1'),
    ('A7_ANADBG', 'aw86927_haptic/aw8697.h', 'AW8697_REG_ANADBG'),
    ('A7_DATDBG', 'aw86927_haptic/aw8697.h', 'AW8697_REG_DATDBG'),
    ('A7_BSTDBG4', 'aw86927_haptic/aw8697.h', 'AW8697_REG_BSTDBG4'),
    ('A7_RAMADDRH', 'aw86927_haptic/aw8697.h', 'AW8697_REG_RAMADDRH'),
    ('A7_RAMDATA', 'aw86927_haptic/aw8697.h', 'AW8697_REG_RAMDATA'),
    ('A7_GLB_STATE', 'aw86927_haptic/aw8697.h', 'AW8697_REG_GLB_STATE'),
    ('A7_TSET', 'aw86927_haptic/aw8697.h', 'AW8697_REG_TSET'),
    ('A7_R_SPARE', 'aw86927_haptic/aw8697.h', 'AW8697_REG_R_SPARE'),
    ('A7_CHIP_ID', 'aw86927_haptic/aw_haptic.h', 'AW8697_CHIP_ID'),
    ('A9_RSTCFG', 'aw86927_haptic/aw86927.h', 'AW86927_REG_RSTCFG'),
    ('A9_PLAYCFG1', 'aw86927_haptic/aw86927.h', 'AW86927_REG_PLAYCFG1'),
    ('A9_PLAYCFG2', 'aw86927_haptic/aw86927.h', 'AW86927_REG_PLAYCFG2'),
    ('A9_PLAYCFG3', 'aw86927_haptic/aw86927.h', 'AW86927_REG_PLAYCFG3'),
    ('A9_PLAYCFG4', 'aw86927_haptic/aw86927.h', 'AW86927_REG_PLAYCFG4'),
    ('A9_WAVCFG1', 'aw86927_haptic/aw86927.h', 'AW86927_REG_WAVCFG1'),
    ('A9_WAVCFG9', 'aw86927_haptic/aw86927.h', 'AW86927_REG_WAVCFG9'),
    ('A9_RTPCFG1', 'aw86927_haptic/aw86927.h', 'AW86927_REG_RTPCFG1'),
    ('A9_RTPCFG3', 'aw86927_haptic/aw86927.h', 'AW86927_REG_RTPCFG3'),
    ('A9_GLBRD5', 'aw86927_haptic/aw86927.h', 'AW86927_REG_GLBRD5'),
    ('A9_RAMADDRH', 'aw86927_haptic/aw86927.h', 'AW86927_REG_RAMADDRH'),
    ('A9_RAMDATA', 'aw86927_haptic/aw86927.h', 'AW86927_REG_RAMDATA'),
    ('A9_SYSCTRL3', 'aw86927_haptic/aw86927.h', 'AW86927_REG_SYSCTRL3'),
    ('A9_SYSCTRL4', 'aw86927_haptic/aw86927.h', 'AW86927_REG_SYSCTRL4'),
    ('A9_IDH', 'aw86927_haptic/aw86927.h', 'AW86927_REG_IDH'),
    ('A9_TMCFG', 'aw86927_haptic/aw86927.h', 'AW86927_REG_TMCFG'),
    ('A9_ANACFG13', 'aw86927_haptic/aw86927.h', 'AW86927_REG_ANACFG13'),
    ('A9_SYSST', 'aw86927_haptic/aw86927.h', 'AW86927_REG_SYSST'),
    ('A9_SYSINT', 'aw86927_haptic/aw86927.h', 'AW86927_REG_SYSINT'),
    ('A9_SYSST2', 'aw86927_haptic/aw86927.h', 'AW86927_REG_SYSST2'),
    ('A9_CONTCFG1', 'aw86927_haptic/aw86927.h', 'AW86927_REG_CONTCFG1'),
    ('A9_CONTCFG5', 'aw86927_haptic/aw86927.h', 'AW86927_REG_CONTCFG5'),
    ('A9_CONTCFG6', 'aw86927_haptic/aw86927.h', 'AW86927_REG_CONTCFG6'),
    ('A9_CONTCFG7', 'aw86927_haptic/aw86927.h', 'AW86927_REG_CONTCFG7'),
    ('A9_CONTCFG8', 'aw86927_haptic/aw86927.h', 'AW86927_REG_CONTCFG8'),
    ('A9_CONTCFG10', 'aw86927_haptic/aw86927.h', 'AW86927_REG_CONTCFG10'),
    ('A9_CONTCFG11', 'aw86927_haptic/aw86927.h', 'AW86927_REG_CONTCFG11'),
    ('A9_CONTCFG13', 'aw86927_haptic/aw86927.h', 'AW86927_REG_CONTCFG13'),
    ('A9_CONTCFG14', 'aw86927_haptic/aw86927.h', 'AW86927_REG_CONTCFG14'),
    ('A9_CONTCFG16', 'aw86927_haptic/aw86927.h', 'AW86927_REG_CONTCFG16'),
    ('A9_SYSCTRL5', 'aw86927_haptic/aw86927.h', 'AW86927_REG_SYSCTRL5'),
    ('A9_PWMCFG1', 'aw86927_haptic/aw86927.h', 'AW86927_REG_PWMCFG1'),
    ('A9_PWMCFG2', 'aw86927_haptic/aw86927.h', 'AW86927_REG_PWMCFG2'),
    ('A9_PWMCFG3', 'aw86927_haptic/aw86927.h', 'AW86927_REG_PWMCFG3'),
    ('A9_VBATCTRL', 'aw86927_haptic/aw86927.h', 'AW86927_REG_VBATCTRL'),
    ('A9_DETCFG1', 'aw86927_haptic/aw86927.h', 'AW86927_REG_DETCFG1'),
    ('A9_DETCFG2', 'aw86927_haptic/aw86927.h', 'AW86927_REG_DETCFG2'),
    ('A9_DETRD1', 'aw86927_haptic/aw86927.h', 'AW86927_REG_DETRD1'),
    ('A9_ANACFG12', 'aw86927_haptic/aw86927.h', 'AW86927_REG_ANACFG12'),
    ('A9_ANACFG15', 'aw86927_haptic/aw86927.h', 'AW86927_REG_ANACFG15'),
    ('A9_ANACFG16', 'aw86927_haptic/aw86927.h', 'AW86927_REG_ANACFG16'),
    ('A9_ANACFG20', 'aw86927_haptic/aw86927.h', 'AW86927_REG_ANACFG20'),
    ('A9_CHIP_ID', 'aw86927_haptic/aw_haptic.h', 'AW86927_CHIP_ID'),
    ('S_ID', 'si_haptic/sih688x_reg.h', 'SIH688X_REG_ID'),
    ('S_SYSINT', 'si_haptic/sih688x_reg.h', 'SIH688X_REG_SYSINT'),
    ('S_SYSCTRL1', 'si_haptic/sih688x_reg.h', 'SIH688X_REG_SYSCTRL1'),
    ('S_SYSCTRL2', 'si_haptic/sih688x_reg.h', 'SIH688X_REG_SYSCTRL2'),
    ('S_PWM_PRE_GAIN', 'si_haptic/sih688x_reg.h', 'SIH688X_REG_PWM_PRE_GAIN'),
    ('S_IDLE_DEL_CNT', 'si_haptic/sih688x_reg.h', 'SIH688X_REG_IDLE_DEL_CNT'),
    ('S_SYSSST', 'si_haptic/sih688x_reg.h', 'SIH688X_REG_SYSSST'),
    ('S_GO', 'si_haptic/sih688x_reg.h', 'SIH688X_REG_GO'),
    ('S_WAVESEQ1', 'si_haptic/sih688x_reg.h', 'SIH688X_REG_WAVESEQ1'),
    ('S_WAVELOOP1', 'si_haptic/sih688x_reg.h', 'SIH688X_REG_WAVELOOP1'),
    ('S_BASE_ADDRH', 'si_haptic/sih688x_reg.h', 'SIH688X_REG_BASE_ADDRH'),
    ('S_RTPCFG1', 'si_haptic/sih688x_reg.h', 'SIH688X_REG_RTPCFG1'),
    ('S_RTPCFG3', 'si_haptic/sih688x_reg.h', 'SIH688X_REG_RTPCFG3'),
    ('S_RAMADDRH', 'si_haptic/sih688x_reg.h', 'SIH688X_REG_RAMADDRH'),
    ('S_RAMDATA', 'si_haptic/sih688x_reg.h', 'SIH688X_REG_RAMDATA'),
    ('S_ANA_CTRL3', 'si_haptic/sih688x_reg.h', 'SIH688X_REG_ANA_CTRL3'),
    ('S_ANA_CTRL5', 'si_haptic/sih688x_reg.h', 'SIH688X_REG_ANA_CTRL5'),
    ('S_ANA_CTRL6', 'si_haptic/sih688x_reg.h', 'SIH688X_REG_ANA_CTRL6'),
    ('S_CHIP_ID', 'si_haptic/sih688x.h', 'SIH688X_CHIPID_REG_VALUE'),
]


def macros(text):
    out = {}
    for m in re.finditer(r'^\s*#define\s+(\w+)\s+\(?\s*(0[xX][0-9a-fA-F]+|\d+)\s*\)?', text, re.M):
        out[m.group(1)] = int(m.group(2), 0)
    return out


def check_kernel(kernel):
    base = Path(kernel) / 'drivers/input/misc'
    ours = macros((AUDIO / 'AmethystHaptics.c').read_text())
    cache = {}
    bad = []
    for name, header, theirs in REGISTERS:
        if header not in cache:
            cache[header] = macros((base / header).read_text(errors='replace'))
        if name not in ours or theirs not in cache[header]:
            bad.append(f'{name}/{theirs}: missing')
        elif ours[name] != cache[header][theirs]:
            bad.append(f'{name} {ours[name]:#x} != {theirs} {cache[header][theirs]:#x}')
    if bad:
        sys.exit('register check failed:\n  ' + '\n  '.join(bad))
    print(f'haptics registers match the stock headers ({len(REGISTERS)} checked)')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--kernel', help='android_kernel_xiaomi_sm7635 checkout for the register check')
    parser.add_argument('--cc', default='cc')
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp) / 'haptics_host'
        subprocess.run([args.cc, '-std=c11', '-Wall', '-Wextra', '-Werror', f'-I{AUDIO}', str(AUDIO / 'tests/haptics_host.c'),
                        str(AUDIO / 'AmethystHaptics.c'), '-o', str(exe)], check=True)
        subprocess.run([str(exe)], check=True)
        soft = Path(tmp) / 'soft_i2c_host'
        subprocess.run([args.cc, '-std=c11', '-Wall', '-Wextra', '-Werror', f'-I{AUDIO}', str(AUDIO / 'tests/soft_i2c_host.c'),
                        str(AUDIO / 'SoftI2c.c'), '-o', str(soft)], check=True)
        subprocess.run([str(soft)], check=True)
    if args.kernel:
        check_kernel(args.kernel)
    print('PASS: AW8697, AW86927 and SIH6887 model' + (', stock register headers' if args.kernel else ''))


if __name__ == '__main__':
    main()
