#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
OUT="${BUILD_DIR:-${ROOT}/build}"
CC="${CC:-cc}"
CXX="${CXX:-c++}"
SAN_FLAGS="${SAN_FLAGS--fsanitize=address,undefined -fno-omit-frame-pointer}"

mkdir -p "${OUT}"

echo "[1/4] Compiling NativeIOA2Core.c (C11, -Wall -Wextra -Werror)..."
${CC} -std=c11 -O1 -g ${SAN_FLAGS} -Wall -Wextra -Werror -Wpedantic \
    -I "${ROOT}/include" -c "${ROOT}/src/NativeIOA2Core.c" -o "${OUT}/NativeIOA2Core.host.o"

echo "[2/4] Checking pure-C11 public header compilation..."
${CC} -std=c11 -O1 -g -Wall -Wextra -Werror -Wpedantic \
    -I "${ROOT}/include" -c "${ROOT}/tests/test_native_ioa2_c11.c" -o "${OUT}/test_native_ioa2_c11.o"

echo "[3/4] Compiling and running C++20 host unit tests..."
${CXX} -std=c++20 -O1 -g ${SAN_FLAGS} -Wall -Wextra -Werror \
    -I "${ROOT}/include" \
    "${ROOT}/tests/test_native_ioa2.cpp" \
    "${OUT}/NativeIOA2Core.host.o" \
    "${OUT}/test_native_ioa2_c11.o" \
    -lm -o "${OUT}/test_native_ioa2"

"${OUT}/test_native_ioa2"

echo "[4/4] Running patch_ioa2_asm.py unit tests..."
python3 "${ROOT}/tests/test_patch_ioa2_asm.py"
