#!/usr/bin/env bash
set -euo pipefail

MOD="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PILOT="$(cd "$MOD/../.." && pwd)"
MODEL="${PILOT_MODEL-a6700}"
case "$MODEL" in
    a6700)
        FW="${PILOT_FW-200}"
        if [[ "$FW" != 200 ]]; then
            echo "SigmaUI: unsupported A6700 PILOT_FW=$FW (expected 200)" >&2
            exit 2
        fi
        TARGET_FLAGS=(-DPILOT_MODEL_A6700 -DSIGMA_FW_200)
        SYSROOT="${PILOT_A6700_SYSROOT:-/home/cameraemu/.cache/a6700-kernel-20230712/a6700-original-boot/pilot-merged-root-test}"
        ;;
    a7c2)
        FW="${PILOT_FW-201}"
        if [[ "$FW" != 201 ]]; then
            echo "SigmaUI: unsupported A7C II PILOT_FW=$FW (expected 201)" >&2
            exit 2
        fi
        TARGET_FLAGS=(-DPILOT_MODEL_A7C2 -DSIGMA_FW_201)
        SYSROOT="${PILOT_A7C2_SYSROOT:-${PILOT_A6700_SYSROOT:-/home/cameraemu/.cache/a6700-kernel-20230712/a6700-original-boot/pilot-merged-root-test}}"
        ;;
    *)
        echo "SigmaUI: unsupported PILOT_MODEL=$MODEL" >&2
        exit 2
        ;;
esac
CC="${AARCH64_CC:-aarch64-linux-gnu-gcc-11}"
OUT="${1:-$PILOT/build/pilot_sigma_ui.so}"
TMP="$(mktemp -d /tmp/pilot-sigma-ui.XXXXXX)"
trap 'rm -rf "$TMP"' EXIT

SRCS=(
    pilot_sigma_ui.c
    sigma_input_hook.c
    sigma_playback.c
    sigma_font_rm.c
    sigma_menu.c
    sigma_live_sd_bench.c
    sigma_live_modules.c
    sigma_lv_hide.c
    sigma_ui_overlay.c
)

mkdir -p "$(dirname "$OUT")"
OBJS=()
for src in "${SRCS[@]}"; do
    obj="$TMP/${src%.c}.o"
    "$CC" "${TARGET_FLAGS[@]}" --sysroot="$SYSROOT" -std=c11 -O2 -march=armv8-a -mno-outline-atomics \
        -fno-stack-protector -fPIC -fvisibility=hidden -Wall -Wextra -Werror \
        -I "$PILOT/patch" -I "$PILOT/sdk" -I "$PILOT/modules/menu_ui" \
        -I "$PILOT/modules/pilot_canvas" -I "$MOD" \
        -c "$MOD/$src" -o "$obj"
    OBJS+=("$obj")
done

"$CC" --sysroot="$SYSROOT" -shared -nostdlib -Wl,-soname,pilot_sigma_ui.so \
    -Wl,--no-undefined -Wl,--build-id=none \
    -L"$SYSROOT/lib" -o "$OUT" "${OBJS[@]}" \
    -l:libpthread.so.0 -l:libdl.so.2 -l:libc.so.6 -lgcc

header="$(readelf -h "$OUT")"
dynamic="$(readelf -d "$OUT")"
symbols="$(readelf --dyn-syms -W "$OUT")"
grep -q AArch64 <<< "$header"
if grep -q TEXTREL <<< "$dynamic"; then exit 1; fi
grep -q 'pilot_module_init' <<< "$symbols"
sha256sum "$OUT"
stat -c '%n %s bytes' "$OUT"
