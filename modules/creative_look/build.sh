#!/usr/bin/env bash
set -euo pipefail

# A7C II (ILCE-7CM2, FW 2.01) only: CP cave / hook addresses and converter
# templates are body-and-firmware-bound.
#
# Link against the camera glibc sysroot so a host toolchain with glibc >= 2.34
# does not emit GLIBC_2.34 / __isoc23_* references that fail to dlopen on camera.
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
MOD="$ROOT/modules/creative_look"
OUT="${1:-$ROOT/build/pilot_creative_look.so}"
CC="${AARCH64_CC:-aarch64-linux-gnu-gcc}"
PYTHON="${PILOT_PYTHON:-python3}"

SYSROOT="${PILOT_SYSROOT:-}"
if [ -z "$SYSROOT" ]; then
    for candidate in \
        "$ROOT/../work/pilot-a7c2/sysroot" \
        "/mnt/d/Code/Sony_Cam_Compare/work/pilot-a7c2/sysroot"; do
        if [ -f "$candidate/lib/libc.so.6" ]; then
            SYSROOT="$(cd "$candidate" && pwd)"
            break
        fi
    done
fi
if [ -z "$SYSROOT" ] || [ ! -f "$SYSROOT/lib/libc.so.6" ]; then
    echo "camera glibc sysroot not found; set PILOT_SYSROOT=<a7c2 sysroot>" >&2
    exit 2
fi

TMP="$(mktemp -d /tmp/pilot-creative-look.XXXXXX)"
trap 'rm -rf "$TMP"' EXIT

cat > "$TMP/isoc23_compat.c" <<'EOF'
long strtol(const char *nptr, char **endptr, int base);
int vsscanf(const char *s, const char *format, __builtin_va_list ap);

long __isoc23_strtol(const char *nptr, char **endptr, int base)
{
    return strtol(nptr, endptr, base);
}

int __isoc23_sscanf(const char *s, const char *format, ...)
{
    __builtin_va_list ap;
    __builtin_va_start(ap, format);
    int r = vsscanf(s, format, ap);
    __builtin_va_end(ap);
    return r;
}
EOF

"$CC" --sysroot="$SYSROOT" -std=c11 -O2 -march=armv8-a -mno-outline-atomics \
    -fPIC -fvisibility=hidden -fno-stack-protector -Wall -Wextra -Werror \
    -c "$TMP/isoc23_compat.c" -o "$TMP/isoc23_compat.o"

CFLAGS_COMMON="-std=c11 -O2 -march=armv8-a -mno-outline-atomics -fno-stack-protector -fPIC -fvisibility=hidden -Wall -Wextra -Werror -DPILOT_MODEL_A7C2"
INCLUDES="-I $ROOT/patch -I $ROOT/sdk -I $ROOT/modules/menu_ui -I $MOD"

# shellcheck disable=SC2086
"$CC" $CFLAGS_COMMON $INCLUDES -c "$MOD/pilot_creative_look.c" -o "$TMP/pilot_creative_look.o"
# shellcheck disable=SC2086
"$CC" $CFLAGS_COMMON $INCLUDES -c "$MOD/cl_core.c" -o "$TMP/cl_core.o"

mkdir -p "$(dirname "$OUT")"
"$CC" -shared -nostdlib -Wl,-soname,"$(basename "$OUT")" \
    -Wl,--no-undefined -Wl,--no-as-needed -Wl,--build-id=none \
    -L"$SYSROOT/lib" -o "$OUT" "$TMP/pilot_creative_look.o" "$TMP/cl_core.o" \
    "$TMP/isoc23_compat.o" \
    -l:libpthread.so.0 -l:libdl.so.2 -l:libc.so.6 -lgcc

readelf -h "$OUT" > "$TMP/eh.txt"
grep -q AArch64 "$TMP/eh.txt"
readelf -d "$OUT" > "$TMP/ed.txt"
! grep -q '(TEXTREL)' "$TMP/ed.txt"
readelf -sW "$OUT" > "$TMP/es.txt"
grep -q 'pilot_module_init' "$TMP/es.txt"
grep -q 'pilot_module_model_a7c2' "$TMP/es.txt"

readelf -V "$OUT" > "$TMP/ev.txt"
VERSIONS="$(grep -oE 'Name: GLIBC_[0-9]+\.[0-9]+' "$TMP/ev.txt" | sort -u)"
if grep -qE 'Name: GLIBC_2\.(2[7-9]|[3-9][0-9])' "$TMP/ev.txt"; then
    echo "unsupported glibc version requirement (camera libc is 2.25/2.26):" >&2
    echo "$VERSIONS" >&2
    exit 1
fi
objdump -T "$OUT" > "$TMP/ot.txt"
if grep -qE '__isoc23_[a-z]+.*\*UND\*' "$TMP/ot.txt"; then
    echo "unresolved __isoc23_* symbol (compat object missing)" >&2
    exit 1
fi
echo "glibc versions: $(echo "$VERSIONS" | tr '\n' ' ')"
"$PYTHON" "$ROOT/tools/verify_module_release.py" creative_look "$OUT" --inspect
