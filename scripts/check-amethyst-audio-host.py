#!/usr/bin/env python3
"""Host checks for the amethyst speaker path (package/audio): builds package/audio/tests/audio_host.c with AmethystAmps.c and
ShengAudioReach.c, writes a synthetic FourSemi preset in the fs19xx.fsm layout (fsm-dev.h: preset_header, dev_list, reg_comm,
reg_scene, info list; CRC-16/ARC as fsm_calc_checksum) and runs the checks on it. It also runs tests/guard_host.c (AmethystGuard.c, the
speaker guard and limiter) and tests/mic_host.c (AmethystMic.c, the microphone sequence against a codec model), and checks that the
probe's limits on the speaker drive are in place.

With --modules <android_kernel_xiaomi_sm7635-modules checkout> it also checks AmethystAmps.c's AW882xx variant table against Xiaomi's
register headers (xiaomi/aw882xx/aw882xx_pid_*_reg.h) and the CRC table's first words against fsm_core.c.
"""
import argparse
import re
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
AUDIO = ROOT / 'package/audio'


def crc16(data):
    crc = 0
    for byte in data:
        crc ^= byte
        for _ in range(8):
            crc = (crc >> 1) ^ 0xa001 if crc & 1 else crc >> 1
    return crc


def unit(reg, pos, length, value):
    return struct.pack('<HH', reg | pos << 8 | length << 12, value)


def dev_list(address, tcoef, common_value):
    info = struct.pack('<H3H', 3, 80, tcoef, 0)
    common = struct.pack('<H', 3) + unit(0x20, 0, 15, common_value) + unit(0x40, 2, 1, 2) + unit(0x00, 0xf, 1, 5)
    scenes = struct.pack('<H', 2) + struct.pack('<H', 0x0001) + unit(0x21, 0, 15, 0xbeef) + struct.pack('<H', 0x0002) + unit(0x22, 0, 15, 0xdead)
    blocks = [(1, info), (2, common), (3, scenes)]
    index_bytes = 4 * len(blocks)
    body, index, at = b'', b'', index_bytes
    for kind, block in blocks:
        index += struct.pack('<HH', at, kind)
        body += block
        at += len(block)
    head = struct.pack('<H8s8sIHHHHHHHHH', 0x8003, b'amethyst', b'xiaomi\0\0', 0, len(body), 0, len(blocks), 0, address, 0x2900, 1, 1, 0)
    assert len(head) == 40
    return head + index + body


def preset():
    lists = [dev_list(0x34, 0x21, 0x1234), dev_list(0x35, 0x22, 0x4321)]
    header_bytes = 28
    offset = header_bytes + 4 * len(lists)
    index, body = b'', b''
    for item in lists:
        index += struct.pack('<HH', offset + len(body), 0)
        body += item
    data = bytearray(struct.pack('<H8s8sIHHH', 1, b'xiaomi\0\0', b'amethyst', 0, 0, 0, len(lists)) + index + body)
    if len(data) % 2:
        data += b'\0'
    struct.pack_into('<H', data, 22, len(data))
    words = (len(data) - header_bytes + 2) // 2
    struct.pack_into('<H', data, 24, crc16(data[26:26 + 2 * words]))
    return bytes(data)


def check_modules(modules):
    base = Path(modules) / 'xiaomi/aw882xx'
    table = re.findall(r'\{0x([0-9a-f]{4}), 0x([0-9a-f]{2}), (\d+), 0x([0-9a-f]{2}), (\d+)\}', (AUDIO / 'AmethystAmps.c').read_text())
    if len(table) != 6:
        raise SystemExit('AmethystAmps.c: expected six AW variants')
    names = {'04': 'SYSCTRL', '05': 'SYSCTRL2', '06': 'I2SCTRL'}
    for pid, hreg, hbit, ereg, ebit in table:
        header = (base / f'aw882xx_pid_{pid}_reg.h').read_text()
        for field, reg, bit in (('HMUTE', hreg, hbit), ('I2SEN', ereg, ebit)):
            note = re.search(rf'/\* {field} bit (\d+) \((\w+) 0x([0-9A-Fa-f]{{2}})\) \*/', header)
            if not note or int(note.group(1)) != int(bit) or int(note.group(3), 16) != int(reg, 16) or not note.group(2).startswith(names[reg]):
                raise SystemExit(f'{pid} {field}: AmethystAmps.c has reg 0x{reg} bit {bit}, the header says {note.group(0) if note else "nothing"}')
        for field, start in (('PWDN', 0), ('AMPPD', 1), ('CHSEL', 10)):
            if not re.search(rf'#define AW_PID_{pid}_{field}_START_BIT\s+\({start}\)', header):
                raise SystemExit(f'{pid}: {field} does not start at bit {start}')
    core = (base / 'fs19xx/fsm_core.c').read_text()
    first = re.search(r'g_crc16table\[CRC16_TABLE_SIZE\] = \{\s*0x0000, (0x[0-9a-f]{4}), (0x[0-9a-f]{4})', core)
    # CRC-16/ARC table entry i is the CRC of the single byte i with a zero register.
    def entry(i):
        crc = i
        for _ in range(8):
            crc = (crc >> 1) ^ 0xa001 if crc & 1 else crc >> 1
        return crc
    if not first or int(first.group(1), 16) != entry(1) or int(first.group(2), 16) != entry(2):
        raise SystemExit('fsm_core.c CRC table is not CRC-16/ARC')
    print(f'PASS: AW variant table matches {base} (6 variants), fsm CRC table is CRC-16/ARC')


def check_limits():
    """No boot argument may drive the speakers harder than 6 dB off and stock's amplifier volume (249)."""
    probe = (AUDIO / 'AmethystAudioProbe.cpp').read_text()
    for text in ('kFsVolumeStock = 249, kAttenLeast = 6;', 'if (gAudio.atten < kAttenLeast) gAudio.atten = kAttenLeast;',
                 'if (gAudio.toneAtten < kAttenLeast) gAudio.toneAtten = kAttenLeast;',
                 'if (gAudio.fsVolume > kFsVolumeStock) gAudio.fsVolume = kFsVolumeStock;', 'cfg.speaker_protection = gAudio.atten >= 6;'):
        if probe.count(text) != 1:
            raise SystemExit(f'AmethystAudioProbe.cpp: speaker limit missing: {text}')
    last_argument = probe.rindex('PE_parse_boot_argn(')
    if probe.index('if (gAudio.atten < kAttenLeast)') < last_argument:
        raise SystemExit('AmethystAudioProbe.cpp: a boot argument is read after the limits')
    print('PASS: speaker drive limits (6 dB, volume 249)')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--modules', help='android_kernel_xiaomi_sm7635-modules checkout for the register table check')
    parser.add_argument('--cc', default='cc')
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        (tmp / 'fs19xx.fsm').write_bytes(preset())
        exe = tmp / 'audio_host'
        subprocess.run([args.cc, '-std=c11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined', '-I', str(AUDIO),
                        str(AUDIO / 'tests/audio_host.c'), str(AUDIO / 'AmethystAmps.c'), str(AUDIO / 'ShengAudioReach.c'),
                        str(AUDIO / 'ShengGpr.c'), '-o', str(exe)], check=True)
        result = subprocess.run([str(exe), str(tmp / 'fs19xx.fsm')])
        if result.returncode:
            raise SystemExit(result.returncode)
        for name, module in (('guard_host', 'AmethystGuard.c'), ('mic_host', 'AmethystMic.c')):
            exe = tmp / name
            subprocess.run([args.cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined', '-I', str(AUDIO),
                            str(AUDIO / f'tests/{name}.c'), str(AUDIO / module), '-lm', '-o', str(exe)], check=True)
            if subprocess.run([str(exe)]).returncode:
                raise SystemExit(1)
    check_limits()
    if args.modules:
        check_modules(args.modules)


if __name__ == '__main__':
    main()
