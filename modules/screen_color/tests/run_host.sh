#!/usr/bin/env bash
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../../.." && pwd)"
CP="${1:-$ROOT/build/cpapp-b.a7c2-patched.bin}"
CC="${HOST_CC:-gcc}"
TMP="$(mktemp -d /tmp/pilot-screen-color-test.XXXXXX)"
trap 'rm -rf "$TMP"' EXIT

[ -f "$CP" ] || { echo "missing A7C II 2.01 CP image: $CP" >&2; exit 2; }

"$CC" -std=c11 -O1 -g -Wall -Wextra -Werror -rdynamic -DPILOT_MODEL_A7C2 \
    -I "$ROOT/patch" -I "$ROOT/sdk" -I "$ROOT/modules/menu_ui" \
    -I "$ROOT/modules/screen_color" \
    "$HERE/test_screen_color_host.c" "$ROOT/modules/screen_color/pilot_screen_color.c" \
    -o "$TMP/test_screen_color_host" -lpthread -ldl

"$TMP/test_screen_color_host" "$CP"
