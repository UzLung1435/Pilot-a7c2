#!/usr/bin/env bash
set -euo pipefail

# A7C II (ILCE-7CM2, FW 2.01) only: the CP cave / hook addresses are body-bound.
#
# IMPORTANT: the camera runs glibc 2.25/2.26.  A host distro toolchain (e.g.
# WSL glibc 2.43) produces pthread_create/dlsym@GLIBC_2.34 and
# __isoc23_strtol@GLIBC_2.38, and the module fails to dlopen on the body with
# "version `GLIBC_2.34' not found".  Always link against the camera sysroot
# libs, and bridge the __isoc23_* header renames with a local compat object.
# The version guard at the end refuses any binary that would fail that way.
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
MOD="$ROOT/modules/screen_color"
OUT="${1:-$ROOT/build/pilot_screen_color.so}"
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

TMP="$(mktemp -d /tmp/pilot-screen-color.XXXXXX)"
trap 'rm -rf "$TMP"' EXIT

cat > "$TMP/isoc23_compat.c" <<'EOF'
/* Bridge glibc >=2.38 __isoc23_* symbol names to camera glibc 2.25 names. */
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

# The compat object must be built with the camera headers so its own
# strtol/vsscanf references stay at GLIBC_2.17.
"$CC" --sysroot="$SYSROOT" -std=c11 -O2 -march=armv8-a -mno-outline-atomics \
    -fPIC -fvisibility=hidden -fno-stack-protector -Wall -Wextra -Werror \
    -c "$TMP/isoc23_compat.c" -o "$TMP/isoc23_compat.o"

mkdir -p "$(dirname "$OUT")"
# Host headers are fine for the module source: all __isoc23_* references are
# satisfied by the compat object above; symbol versions come from the sysroot
# libraries at link time.
"$CC" -std=c11 -O2 -march=armv8-a -mno-outline-atomics \
    -fno-stack-protector -fPIC -fvisibility=hidden -Wall -Wextra -Werror \
    -DPILOT_MODEL_A7C2 \
    -I "$ROOT/patch" -I "$ROOT/sdk" -I "$ROOT/modules/menu_ui" -I "$MOD" \
    -c "$MOD/pilot_screen_color.c" -o "$TMP/pilot_screen_color.o"

"$CC" -shared -nostdlib -Wl,-soname,"$(basename "$OUT")" \
    -Wl,--no-undefined -Wl,--no-as-needed -Wl,--build-id=none \
    -L"$SYSROOT/lib" -o "$OUT" "$TMP/pilot_screen_color.o" "$TMP/isoc23_compat.o" \
    -l:libpthread.so.0 -l:libdl.so.2 -l:libc.so.6 -lgcc

readelf -h "$OUT" | grep -q AArch64
! readelf -d "$OUT" | grep -q '(TEXTREL)'
readelf -sW "$OUT" | grep -q 'pilot_module_init'
readelf -sW "$OUT" | grep -q 'pilot_module_model_a7c2'

# --- camera glibc compatibility guard -------------------------------------
VERSIONS="$(readelf -V "$OUT" | grep -oE 'Name: GLIBC_[0-9]+\.[0-9]+' | sort -u)"
if readelf -V "$OUT" | grep -qE 'Name: GLIBC_2\.(2[7-9]|[3-9][0-9])'; then
    echo "unsupported glibc version requirement (camera libc is 2.25/2.26):" >&2
    echo "$VERSIONS" >&2
    exit 1
fi
if objdump -T "$OUT" | grep -qE '__isoc23_[a-z]+.*\*UND\*'; then
    echo "unresolved __isoc23_* symbol (compat object missing)" >&2
    exit 1
fi
echo "glibc versions: $(echo "$VERSIONS" | tr '\n' ' ')"
"$PYTHON" "$ROOT/tools/verify_module_release.py" screen_color "$OUT" --inspect
