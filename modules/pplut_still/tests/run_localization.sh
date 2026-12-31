#!/usr/bin/env bash
set -euo pipefail
MOD=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
ROOT=$(cd "$MOD/../.." && pwd)
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT

# Host build incorporates the real module option table but never runs its init.
"${HOST_CC:-cc}" -std=c11 -O2 -Wall -Wextra -Werror -Wno-unused-function \
    -I"$ROOT/patch" -I"$ROOT/sdk" -I"$ROOT/modules/menu_ui" \
    -rdynamic "$MOD/tests/test_localization.c" "$MOD/cp_still_image.c" \
    -pthread -ldl -o "$TMP/test_localization"
"$TMP/test_localization"
