#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Post-process arm64e assembly emitted for NativeIOA2Audio.cpp.

1. Removes the __DATA,__mod_init_func entry so OSMetaClass registration runs
   explicitly only after com.apple.iokit.IOAudio2Family is loaded.
2. Promotes the global initializer label to .globl for explicit invocation.
3. Rewrites the 6 unnamed IOAudio2Device placeholder vtable slot PAC
   discriminators to the exact iOS 27.0.1 (24A446) values.
4. Optionally verifies all 197/197 vtable PAC discriminators against a local
   decompressed kernelcache.
"""

from __future__ import annotations

import argparse
from pathlib import Path
import re
import struct
import sys

PLACEHOLDER_DISCRIMINATORS_24A446: dict[str, int] = {
    "__ZN14IOAudio2Device12_ioa2Slot568Eyyyyyy": 0x37D6,
    "__ZN14IOAudio2Device12_ioa2Slot578Ejjj": 0x10F0,
    "__ZN14IOAudio2Device12_ioa2Slot580Ejj": 0xF966,
    "__ZN14IOAudio2Device12_ioa2Slot588Eyyyyyy": 0x3918,
    "__ZN14IOAudio2Device12_ioa2Slot590EP24IOAudio2DeviceUserClient": 0x0782,
    "__ZN14IOAudio2Device12_ioa2Slot5e0EPvy": 0x5373,
}

DEFAULT_VTABLE_VA_24A446 = 0xFFFFFFF008272528
DEFAULT_VTABLE_SLOTS = 197


def patch_assembly(
    text: str,
    init_symbol: str,
    placeholders: dict[str, int],
) -> tuple[str, list[str]]:
    lines = text.splitlines()
    out_lines: list[str] = []
    in_mod_init = False
    mod_init_stripped = False
    mod_init_quad_stripped = False
    promoted_init = False
    patched: set[str] = set()

    for line in lines:
        stripped = line.strip()
        if stripped.startswith(".section") and "__mod_init_func" in stripped:
            in_mod_init = True
            mod_init_stripped = True
            continue
        if in_mod_init:
            if (
                not stripped
                or stripped.startswith(";")
                or stripped.startswith((".p2align", ".align", ".balign"))
            ):
                continue
            if stripped.startswith((".quad", ".xword")):
                if init_symbol not in stripped:
                    raise RuntimeError(f"unexpected entry in __mod_init_func: {stripped}")
                mod_init_quad_stripped = True
                continue
            in_mod_init = False

        if stripped.startswith(f"{init_symbol}:"):
            out_lines.append(f"\t.globl\t{init_symbol}")
            promoted_init = True

        for sym, disc in placeholders.items():
            if sym in line and "@AUTH(ia," in line:
                line = re.sub(
                    rf"({re.escape(sym)})@AUTH\(ia,\d+,addr\)",
                    rf"\1@AUTH(ia,{disc},addr)",
                    line,
                )
                patched.add(sym)

        out_lines.append(line)

    if not mod_init_stripped or not mod_init_quad_stripped:
        raise RuntimeError(f"expected __DATA,__mod_init_func entry for {init_symbol} in input assembly")
    if not promoted_init:
        raise RuntimeError(f"expected initializer label {init_symbol}: in input assembly")
    if patched != set(placeholders):
        missing = sorted(set(placeholders) - patched)
        raise RuntimeError(f"failed to patch placeholder PAC discriminators: {missing}")

    return "\n".join(out_lines) + "\n", out_lines


def extract_vtable_discriminators(lines: list[str], vtable_symbol: str) -> list[int]:
    in_vt = False
    divs: list[int] = []
    for line in lines:
        s = line.strip()
        if s.startswith(f"{vtable_symbol}:"):
            in_vt = True
            continue
        if in_vt:
            if s.startswith(".quad"):
                m = re.search(r"@AUTH\(ia,(\d+),addr\)", s)
                if m:
                    divs.append(int(m.group(1)))
            elif s.startswith(".") or s.endswith(":"):
                if s.startswith((".p2align", ".globl", ".weak")):
                    continue
                if divs:
                    break
    return divs


def verify_against_kernelcache(
    actual_divs: list[int],
    kernelcache: Path,
    vtable_va: int,
    slot_count: int,
) -> None:
    kc = kernelcache.read_bytes()
    if len(kc) < 32 or struct.unpack_from("<I", kc, 0)[0] != 0xFEEDFACF:
        raise RuntimeError(f"{kernelcache} is not a 64-bit little-endian Mach-O")
    ncmds = struct.unpack_from("<I", kc, 16)[0]
    off = 32
    segs: list[tuple[int, int, int, int]] = []
    for _ in range(ncmds):
        cmd_id, cmd_sz = struct.unpack_from("<II", kc, off)
        if cmd_id == 0x19:  # LC_SEGMENT_64
            vm, vs, fo, fs = struct.unpack_from("<QQQQ", kc, off + 24)
            segs.append((vm, vs, fo, fs))
        off += cmd_sz

    vt_off = None
    for vm, _vs, fo, fs in segs:
        if vm <= vtable_va < vm + fs:
            vt_off = fo + (vtable_va - vm)
            break
    if vt_off is None:
        raise RuntimeError(f"vtable VA {vtable_va:#x} not found in {kernelcache}")

    expected_divs: list[int] = []
    for idx in range(slot_count):
        raw = struct.unpack_from("<Q", kc, vt_off + idx * 8)[0]
        if not ((raw >> 63) & 1):
            raise RuntimeError(f"non-authenticated vtable entry at vt+{idx * 8:#x}")
        expected_divs.append((raw >> 32) & 0xFFFF)

    if len(actual_divs) != len(expected_divs):
        raise RuntimeError(
            f"vtable slot count mismatch: got {len(actual_divs)}, expected {len(expected_divs)}"
        )

    mismatches = [
        (idx * 8, actual_divs[idx], expected_divs[idx])
        for idx in range(slot_count)
        if actual_divs[idx] != expected_divs[idx]
    ]
    if mismatches:
        preview = ", ".join(
            f"vt+{off_b:#x}: got {got:#x} expected {exp:#x}" for off_b, got, exp in mismatches[:10]
        )
        raise RuntimeError(f"vtable PAC discriminator mismatches ({len(mismatches)}): {preview}")


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--in", dest="inp", required=True, type=Path, help="Input raw .s file")
    ap.add_argument("--out", dest="out", required=True, type=Path, help="Output patched .s file")
    ap.add_argument(
        "--init-symbol",
        default="__GLOBAL__sub_I_NativeIOA2Audio.cpp",
        help="Static initializer symbol to promote to .globl",
    )
    ap.add_argument(
        "--vtable-symbol",
        default="__ZTV16NativeIOA2Device",
        help="Vtable label to verify against kernelcache",
    )
    ap.add_argument(
        "--kernelcache",
        type=Path,
        default=None,
        help="Optional local decompressed kernelcache for 197/197 PAC verification",
    )
    ap.add_argument(
        "--vtable-va",
        type=lambda s: int(s, 0),
        default=DEFAULT_VTABLE_VA_24A446,
        help="Unslid IOAudio2Device vtable VA (pointing to first slot after RTTI)",
    )
    ap.add_argument(
        "--slot-count",
        type=int,
        default=DEFAULT_VTABLE_SLOTS,
        help="Expected authenticated vtable slot count",
    )
    args = ap.parse_args()

    patched_text, out_lines = patch_assembly(
        args.inp.read_text(encoding="utf-8"),
        args.init_symbol,
        PLACEHOLDER_DISCRIMINATORS_24A446,
    )
    actual_divs = extract_vtable_discriminators(out_lines, args.vtable_symbol)
    if len(actual_divs) != args.slot_count:
        raise RuntimeError(
            f"{args.vtable_symbol}: found {len(actual_divs)} @AUTH slots, expected {args.slot_count}"
        )
    if args.kernelcache is not None:
        verify_against_kernelcache(actual_divs, args.kernelcache, args.vtable_va, args.slot_count)
        print(f"patch_ioa2_asm: verified {len(actual_divs)}/{args.slot_count} PAC vtable slots exact")
    else:
        print(f"patch_ioa2_asm: patched 6 placeholder slots ({len(actual_divs)} @AUTH slots present)")

    args.out.write_text(patched_text, encoding="utf-8")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except RuntimeError as exc:
        print(f"patch_ioa2_asm: ERROR: {exc}", file=sys.stderr)
        raise SystemExit(1)
