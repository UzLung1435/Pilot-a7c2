#!/usr/bin/env bash
set -euo pipefail
MOD=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
ROOT=$(cd "$MOD/../.." && pwd)
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT

# Override the camera's lockfile path only for this simulated host test.
"${HOST_CC:-cc}" -std=c11 -O2 -Wall -Wextra -Werror \
    "-DPILOT_CPMEM_LOCK_PATH=\"$TMP/cp_alloc.lock\"" \
    -I"$ROOT/patch" -I"$ROOT/sdk" \
    "$MOD/test_cp_still_image.c" "$MOD/cp_still_image.c" \
    -pthread -ldl -o "$TMP/test_cp_still_image"
"$TMP/test_cp_still_image"
