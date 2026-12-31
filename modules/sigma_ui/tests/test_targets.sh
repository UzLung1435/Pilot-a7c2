#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
unset PILOT_MODEL PILOT_FW
bash build.sh "$tmp/default.so"
PILOT_MODEL=a6700 PILOT_FW=200 bash build.sh "$tmp/explicit.so"
cmp "$tmp/default.so" "$tmp/explicit.so"
if [[ $# -gt 0 ]]; then cmp "$tmp/default.so" "$1"; fi
reject() {
    local status=0
    PILOT_MODEL="$1" PILOT_FW="$2" bash build.sh "$tmp/rejected.so" || status=$?
    [[ $status == 2 && ! -e "$tmp/rejected.so" ]]
}
reject a7c2 200
reject unknown 200
reject a6700 999
flags=(-DPILOT_MODEL_A6700 -DSIGMA_FW_200 -Wall -Wextra -Werror
       -I../../sdk -I../../patch -I../menu_ui -I../pilot_canvas -I.)
gcc "${flags[@]}" -fsyntax-only sigma_cam.c
gcc "${flags[@]}" -O2 -ffunction-sections -fdata-sections -Wl,--gc-sections \
    -Wl,--export-dynamic-symbol=pilot_ui_get_language_code_v1 \
    tests/test_overview.c sigma_live_sd_bench.c sigma_live_modules.c sigma_font_rm.c -ldl -pthread -o "$tmp/navigation"
"$tmp/navigation"
gcc "${flags[@]}" -O2 -ffunction-sections -fdata-sections -Wl,--gc-sections \
    tests/test_input_wait.c -ldl -pthread -o "$tmp/input_wait"
"$tmp/input_wait"

gcc "${flags[@]}" -O2 -ffunction-sections -fdata-sections -Wl,--gc-sections \
    -rdynamic tests/test_playback.c -ldl -pthread -o "$tmp/playback"
"$tmp/playback"

bash tests/run_localization.sh
