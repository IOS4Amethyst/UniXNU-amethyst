#!/bin/bash
# Usage: check-load-member-function-pointer.sh CLANG
set -eu; C=$1; cd "$(dirname "$0")"; T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
F="-target arm64e-apple-ios27.0 -mkernel -O2 -fptrauth-calls -fptrauth-returns -fptrauth-intrinsics -fptrauth-function-pointer-type-discrimination -fptrauth-vtable-pointer-address-discrimination -fptrauth-vtable-pointer-type-discrimination -std=gnu++20"
$C $F -S load-member-function-pointer.cpp -o "$T/a.s"
body() { sed -n "/^_$1:/,/cfi_endproc/p" "$T/a.s"; }
fail() { echo "FAIL $1"; body "$2"; exit 1; }
! grep -q vfpthunk "$T/a.s" || { echo "FAIL a thunk is used"; exit 1; }
[ "$(body overridden | grep -cE '^\s+(autda|ldraa|autdza)')" -ge 2 ] || fail "both vtables are authenticated" overridden
[ "$(body overridden | grep -cE '^\s+aut(ia|iza)')" -ge 2 ] || fail "both entries are authenticated" overridden
body opaque | grep -qE '^\s+paciza' || fail "void * is signed with IA, 0" opaque
body direct | grep -qE '_ZN4Base5plainEi' || fail "a non-virtual function is returned directly" direct
body call | grep -qE '^\s+b(l)?ra' || fail "the call is authenticated" call
! grep -q '_fallback$' <(body with_fallback | grep -E '^\s+bl?\s'; body plain_fallback | grep -E '^\s+bl?\s') || fail "the null fallback is dead code" with_fallback
for b in BAD1 BAD2; do ! $C $F -D$b -fsyntax-only load-member-function-pointer.cpp 2> "$T/e" && grep -q "requires" "$T/e" || { echo "FAIL $b accepted"; cat "$T/e"; exit 1; }; done
$C -target arm64-apple-ios17.0 -mkernel -O2 -std=gnu++20 -S load-member-function-pointer.cpp -o "$T/b.s"   # no pointer signing
echo PASS
