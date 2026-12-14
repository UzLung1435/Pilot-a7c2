#!/usr/bin/env bash
# Build the A7 C II still-mode PPLUT field-test module.
#
#   PILOT_SYSROOT=../work/pilot-a7c2/sysroot bash modules/pplut_still_a7c2/build.sh
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
MOD="$ROOT/modules/pplut_still_a7c2"
OUT="${1:-$ROOT/build/pilot_pplut_still_a7c2.so}"
SYSROOT="${PILOT_SYSROOT:-$ROOT/../work/pilot-a7c2/sysroot}"
CC="${PILOT_CC:-aarch64-linux-gnu-gcc}"

[ -d "$SYSROOT/usr/include" ] || { echo "sysroot $SYSROOT has no usr/include" >&2; exit 1; }
command -v "$CC" >/dev/null 2>&1 || { echo "compiler $CC not found" >&2; exit 1; }
[ -f "$MOD/a7c2_cp_stub.h" ] || { echo "run gen_cp_stub.py first" >&2; exit 1; }

TMP="$(mktemp -d /tmp/pilot-pplut-a7c2.XXXXXX)"
trap 'rm -rf "$TMP"' EXIT
mkdir -p "$(dirname "$OUT")"

COMMON=(--sysroot="$SYSROOT" -I "$SYSROOT/usr/include" -std=gnu11 -O2 -march=armv8-a
        -mno-outline-atomics -fno-stack-protector -fPIC -fvisibility=hidden
        -Wall -Wextra -Werror -DPILOT_MODEL_A7C2)
INC=(-I "$ROOT/patch" -I "$ROOT/sdk" -I "$MOD")

"$CC" "${COMMON[@]}" "${INC[@]}" -c "$MOD/pilot_pplut_still_a7c2.c" -o "$TMP/module.o"
"$CC" --sysroot="$SYSROOT" -shared -nostdlib -Wl,-soname,pilot_pplut_still_a7c2.so \
      -Wl,--no-undefined -Wl,--no-as-needed -Wl,--build-id=none \
      -L"$SYSROOT/lib" -L"$SYSROOT/usr/lib" -o "$OUT" "$TMP/module.o" \
      -l:libpthread.so.0 -l:libdl.so.2 -l:libc.so.6 -lgcc

readelf -h "$OUT" | grep -q AArch64 || { echo "not AArch64" >&2; exit 1; }
if readelf -d "$OUT" | grep -q '(TEXTREL)'; then echo "TEXTREL" >&2; exit 1; fi
for sym in pilot_module_init pilot_module_model_a7c2; do
    readelf --dyn-syms -W "$OUT" | grep -qF "$sym" || { echo "missing $sym" >&2; exit 1; }
done
if readelf --dyn-syms -W "$OUT" | grep -q '__isoc23_'; then
    echo "glibc 2.38+ symbols found" >&2; exit 1
fi
MAX_GLIBC="$(readelf -VW "$OUT" | grep -oE 'GLIBC_[0-9]+\.[0-9]+' | sed 's/^GLIBC_//' | sort -uV | tail -1 || true)"
[ -n "$MAX_GLIBC" ] && echo "glibc requirement: <= GLIBC_$MAX_GLIBC (camera provides 2.25)"

sha256sum "$OUT"
stat -c '%n %s bytes' "$OUT"
