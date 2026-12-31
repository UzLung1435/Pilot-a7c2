#!/usr/bin/env bash
# Shared by pilot_lcdcal.so and the optional SDB panel probe.
if [[ ${PILOT_MODEL:-a6700} != a6700 || ${PILOT_FW:-200} != 200 ]]; then
    echo "lcdcal supports only PILOT_MODEL=a6700 PILOT_FW=200" >&2
    exit 2
fi

build_lcdcal_ap() {
    local out=$1 soname=$2
    shift 2
    local root cc sysroot
    root=$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)
    cc=${AARCH64_CC:-aarch64-linux-gnu-gcc-11}
    sysroot=${PILOT_A6700_SYSROOT:-/home/cameraemu/.cache/a6700-kernel-20230712/a6700-original-boot/pilot-merged-root-test}
    if [[ ! -f "$sysroot/lib/libc.so.6" ]]; then
        echo "Set PILOT_A6700_SYSROOT to the camera sysroot containing lib/libc.so.6" >&2
        return 1
    fi
    mkdir -p "$(dirname "$out")"
    local headers=(--sysroot="$sysroot")
    if [[ -d "$sysroot/usr/include" ]]; then
        headers=(-I"$sysroot/usr/include")
    fi
    "$cc" "${headers[@]}" -std=c11 -O2 -march=armv8-a -mno-outline-atomics \
        -fno-stack-protector -fPIC -fvisibility=hidden -Wall -Wextra -Werror \
        -DPILOT_MODEL_A6700 -ffunction-sections -fdata-sections -I"$root/patch" -I"$root/sdk" "$@" \
        -shared -nostdlib -Wl,-soname,"$soname" -Wl,--gc-sections,--no-undefined,--build-id=none \
        -L"$sysroot/lib" -l:libpthread.so.0 -l:libdl.so.2 -l:libm.so.6 -l:libc.so.6 -lgcc -o "$out"
}
