# Patched clang for the arm64e iOS 27 kernel

**LLVM version:** llvm-project commit `58c46bae21181fb4240cf964461bea738d96d50e` (2026-09-11, `main`, reports itself as 24.0.0git).
A git hash shown by `clang --version` can be wrong when the source was unpacked inside another git repository; use the commit above.

| Patch, in this order | What it adds |
| --- | --- |
| `llvm-xnu-builtin-type.patch` | UniXNU's own patch (unchanged copy): `__builtin_xnu_type_signature`, `_summary` and `_types_compatible` for `kalloc_type` |
| `llvm-all.patch` | `__ptrauth(..., "authenticates-null-values")`: null is signed and authenticated too. `__builtin_load_member_function_pointer`: without it the kernel builds, but the display never powers on |

## Build

    git init llvm-project && cd llvm-project
    git fetch --depth 1 https://github.com/llvm/llvm-project 58c46bae21181fb4240cf964461bea738d96d50e
    git checkout FETCH_HEAD
    git apply /path/to/toolchain/llvm-xnu-builtin-type.patch
    git apply /path/to/toolchain/llvm-all.patch
    cmake -G Ninja -S llvm -B build -DCMAKE_BUILD_TYPE=Release -DLLVM_ENABLE_PROJECTS=clang \
      -DLLVM_TARGETS_TO_BUILD=AArch64 -DLLVM_ENABLE_ASSERTIONS=ON -DLLVM_INCLUDE_TESTS=OFF \
      -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++
    ninja -C build clang LTO
    /path/to/toolchain/tests/check-load-member-function-pointer.sh "$PWD/build/bin/clang"    # must print PASS

## Also needed for the kernel

- `core-linux-arm64e.patch` goes on UniXNU core c161c9b, not on LLVM. It sets the arm64e target and the pointer signing flags
  that Apple's clang turns on by itself.
- The kernel is linked with LTO, so ld64 (cctools-port) must be built with LTO support and use the `libLTO` from this same build.
- Upstream clang writes CPU subtype `0x80000002` in the kernel's Mach-O header where Apple's writes `0xc0000002`. The boot loader
  refuses the first one; `scripts/bringup-24A446/prepare-d94-kernel.py --other-compiler` corrects it.
