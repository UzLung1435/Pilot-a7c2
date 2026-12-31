#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Host-side language tests. No camera access.
set -euo pipefail
cd "$(dirname "$0")/../../.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
cc=${CC:-cc}
flags=(-std=c11 -O1 -UNDEBUG -Isdk -Ipatch -Imodules/menu_ui)
for test in language_de test_navigation; do
    "$cc" "${flags[@]}" -rdynamic "modules/menu_ui/tests/$test.c" -ldl -pthread -o "$tmp/$test"
    "$tmp/$test"
done
"$cc" "${flags[@]}" -O2 -ffunction-sections -fdata-sections -Wl,--gc-sections \
    -Wl,--export-dynamic-symbol=pilot_ui_get_language_v1 \
    modules/video_modes/tests/test_localization.c -ldl -pthread -o "$tmp/video_localization"
"$tmp/video_localization"
echo "PASS EN/ZH/DE localization integration"
