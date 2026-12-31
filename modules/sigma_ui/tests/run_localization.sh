#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
flags=(-DPILOT_MODEL_A6700 -DSIGMA_FW_200 -Wall -Wextra -Werror
       -I../../sdk -I../../patch -I../menu_ui -I../pilot_canvas -I.)
gcc "${flags[@]}" -O2 -ffunction-sections -fdata-sections -Wl,--gc-sections \
    -Wl,--export-dynamic-symbol=pilot_ui_get_language_code_v1 \
    tests/test_localization.c -ldl -pthread -o "$tmp/localization"
"$tmp/localization"
