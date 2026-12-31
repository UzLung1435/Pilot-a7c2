#!/usr/bin/env bash
# Shared by the module and host fixtures.
lcdcal_dir=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
PYTHON=${PILOT_PYTHON:-${PYTHON:-python3}}

build_lcdcal_cp() {
    local dir=$1 gcc=${PILOT_THUMB_PREFIX:-arm-linux-gnueabihf-}gcc
    local cc
    if [[ -n ${PILOT_THUMB_PREFIX:-} ]] || command -v "$gcc" >/dev/null; then
        # Keep lcd_curve at offset zero and the entry stubs ahead of their callees.
        cc=("$gcc" -Os -fno-toplevel-reorder)
    else
        cc=(clang --target=arm-none-eabi -Oz)
    fi
    "${cc[@]}" -mthumb -mcpu=cortex-a15 -mfloat-abi=soft -ffreestanding \
        -fno-stack-protector -fno-unwind-tables -Wall -Werror \
        -c "$lcdcal_dir/src/display_cp.c" -o "$dir/display_cp.o"
    "$PYTHON" "$lcdcal_dir/tools/display_object.py" "$dir/display_cp.o" "$dir/display_object.h"
}
