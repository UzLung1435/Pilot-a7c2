#!/usr/bin/env bash
# Build the A7 C II open-gate module (pilot_a7c2_open_gate.so).
#
# The module only targets the ILCE-7CM2 (A7 C II) on firmware 2.01: every
# address in a7c2_open_gate_tables.h belongs to that body.  Build with the
# camera's own sysroot, as the framework DSO is built:
#
#   PILOT_SYSROOT=../work/pilot-a7c2/sysroot bash build.sh [out.so]
#
# The default sysroot is ../work/pilot-a7c2/sysroot next to this checkout.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
MOD="$ROOT/modules/a7c2_open_gate"
OUT="${1:-$ROOT/build/pilot_a7c2_open_gate.so}"
SYSROOT="${PILOT_SYSROOT:-$ROOT/../work/pilot-a7c2/sysroot}"
CC="${PILOT_CC:-aarch64-linux-gnu-gcc}"

if [ ! -d "$SYSROOT/usr/include" ]; then
    echo "sysroot $SYSROOT has no usr/include; set PILOT_SYSROOT" >&2
    exit 1
fi
if ! command -v "$CC" >/dev/null 2>&1; then
    echo "compiler $CC not found; set PILOT_CC" >&2
    exit 1
fi

TMP="$(mktemp -d /tmp/pilot-a7c2-open-gate.XXXXXX)"
trap 'rm -rf "$TMP"' EXIT
mkdir -p "$(dirname "$OUT")"

COMMON=(--sysroot="$SYSROOT" -I "$SYSROOT/usr/include" -std=c11 -O2 -march=armv8-a -mno-outline-atomics
        -fno-stack-protector -fPIC -fvisibility=hidden -Wall -Wextra -Werror
        -DPILOT_MODEL_A7C2)
INC=(-I "$ROOT/patch" -I "$ROOT/sdk" -I "$MOD")
LINK=(--sysroot="$SYSROOT" -shared -nostdlib
      -Wl,--no-undefined -Wl,--no-as-needed -Wl,--build-id=none
      -Wl,--soname,pilot_a7c2_open_gate.so)

"$CC" "${COMMON[@]}" "${INC[@]}" -c "$MOD/pilot_a7c2_open_gate.c" -o "$TMP/module.o"
"$CC" "${COMMON[@]}" "${INC[@]}" -c "$MOD/dsq_menu.c" -o "$TMP/dsq_menu.o"
"$CC" "${LINK[@]}" -L"$SYSROOT/lib" -L"$SYSROOT/usr/lib" -o "$OUT" "$TMP/module.o" "$TMP/dsq_menu.o" \
    -l:libpthread.so.0 -l:libdl.so.2 -l:libc.so.6 -lgcc

ELF_HEADER="$(readelf -h "$OUT")"
ELF_DYNAMIC="$(readelf -d "$OUT")"
ELF_SYMBOLS="$(readelf -sW "$OUT")"

grep -q AArch64 <<<"$ELF_HEADER" || { echo "not an AArch64 object" >&2; exit 1; }
if grep -q '(TEXTREL)' <<<"$ELF_DYNAMIC"; then
    echo "text relocation found in $(basename "$OUT")" >&2
    exit 1
fi
grep -qE 'GLOBAL.*pilot_module_init' <<<"$ELF_SYMBOLS" || {
    echo "pilot_module_init is not exported" >&2
    exit 1
}
grep -q 'pilot_module_model_a7c2' <<<"$ELF_SYMBOLS" || {
    echo "pilot_module_model_a7c2 missing (model marker not exported)" >&2
    exit 1
}
if grep -q '__isoc23_' <<<"$ELF_SYMBOLS"; then
    echo "references __isoc23_*: built against newer glibc headers than the camera's" >&2
    exit 1
fi
MAX_GLIBC="$(readelf -VW "$OUT" | grep -oE 'GLIBC_[0-9]+\.[0-9]+' | sed 's/^GLIBC_//' | sort -uV | tail -1 || true)"
if [ -n "$MAX_GLIBC" ]; then
    major="${MAX_GLIBC%%.*}"
    minor="${MAX_GLIBC##*.}"
    if [ "$major" -gt 2 ] || { [ "$major" -eq 2 ] && [ "$minor" -gt 25 ]; }; then
        echo "requires GLIBC_$MAX_GLIBC but the camera provides glibc 2.25" >&2
        exit 1
    fi
    echo "glibc requirement: <= GLIBC_$MAX_GLIBC (camera provides 2.25)"
fi

sha256sum "$OUT"
stat -c '%n %s bytes' "$OUT"
