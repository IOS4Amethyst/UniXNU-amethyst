#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Host unit tests for scripts/patch_ioa2_asm.py."""

import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SCRIPT = ROOT / "scripts/patch_ioa2_asm.py"

PLACEHOLDERS = [
    ("__ZN14IOAudio2Device12_ioa2Slot568Eyyyyyy", 14294),
    ("__ZN14IOAudio2Device12_ioa2Slot578Ejjj", 4336),
    ("__ZN14IOAudio2Device12_ioa2Slot580Ejj", 63846),
    ("__ZN14IOAudio2Device12_ioa2Slot588Eyyyyyy", 14616),
    ("__ZN14IOAudio2Device12_ioa2Slot590EP24IOAudio2DeviceUserClient", 1922),
    ("__ZN14IOAudio2Device12_ioa2Slot5e0EPvy", 21363),
]


def make_sample_asm(include_mod_init: bool = True, slots: int = 197) -> str:
    lines = [
        "\t.text",
        "\t.p2align\t2",
        "__GLOBAL__sub_I_NativeIOA2Audio.cpp:",
        "\tretab",
        "\t.section\t__DATA_CONST,__const",
        "__ZTV16NativeIOA2Device:",
        "\t.xword\t0",
        "\t.xword\t0",
    ]
    for sym, _ in PLACEHOLDERS:
        lines.append(f"\t.quad\t{sym}@AUTH(ia,9999,addr)")
    for i in range(slots - len(PLACEHOLDERS)):
        lines.append(f"\t.quad\t__ZN9IOService4slot{i}Ev@AUTH(ia,{100 + i},addr)")
    if include_mod_init:
        lines.extend([
            "\t.section\t__DATA,__mod_init_func,mod_init_funcs",
            "\t.p2align\t3, 0x0",
            "\t.quad\t__GLOBAL__sub_I_NativeIOA2Audio.cpp",
            "\t.no_dead_strip\t__ZL20NativeIOA2Device_ktv",
            ".zerofill __DATA,__bss,__MergedGlobals,400,3 ; @_MergedGlobals",
            "\t.file\t83 \"/src\" \"NativeIOA2Audio.h\"",
        ])
    lines.append("\t.subsections_via_symbols")
    return "\n".join(lines) + "\n"


def main() -> int:
    with tempfile.TemporaryDirectory() as td:
        d = Path(td)
        raw = d / "raw.s"
        out = d / "out.s"
        raw.write_text(make_sample_asm(), encoding="utf-8")
        res = subprocess.run(
            [sys.executable, str(SCRIPT), "--in", str(raw), "--out", str(out)],
            capture_output=True,
            text=True,
        )
        assert res.returncode == 0, res.stderr
        text = out.read_text(encoding="utf-8")
        assert "__mod_init_func" not in text
        assert "\t.globl\t__GLOBAL__sub_I_NativeIOA2Audio.cpp\n__GLOBAL__sub_I_NativeIOA2Audio.cpp:" in text
        assert ".quad\t__GLOBAL__sub_I_NativeIOA2Audio.cpp" not in text
        assert ".no_dead_strip\t__ZL20NativeIOA2Device_ktv" in text
        assert ".zerofill __DATA,__bss,__MergedGlobals,400,3" in text
        assert ".file\t83" in text
        for sym, expected in PLACEHOLDERS:
            assert f"{sym}@AUTH(ia,{expected},addr)" in text, f"missing {sym}"

        # Missing __mod_init_func must fail
        raw.write_text(make_sample_asm(include_mod_init=False), encoding="utf-8")
        res_bad = subprocess.run(
            [sys.executable, str(SCRIPT), "--in", str(raw), "--out", str(out)],
            capture_output=True,
            text=True,
        )
        assert res_bad.returncode != 0

        # Wrong vtable slot count must fail
        raw.write_text(make_sample_asm(slots=196), encoding="utf-8")
        res_bad2 = subprocess.run(
            [sys.executable, str(SCRIPT), "--in", str(raw), "--out", str(out)],
            capture_output=True,
            text=True,
        )
        assert res_bad2.returncode != 0

    print("test_patch_ioa2_asm: ALL PASSED")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
