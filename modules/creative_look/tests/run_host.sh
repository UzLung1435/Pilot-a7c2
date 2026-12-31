#!/usr/bin/env bash
set -euo pipefail
MOD="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT
gcc -std=c11 -O2 -Wall -Wextra -Werror -I"$MOD" \
    "$MOD/cl_core.c" "$MOD/tests/test_creative_look_host.c" -o "$TMP/test_cl"
cd "$MOD"
"$TMP/test_cl" "$MOD/tests/data"
if [ "$(uname -s)" = "Linux" ] && [ -f "$MOD/tests/run_runtime_host.sh" ]; then
    bash "$MOD/tests/run_runtime_host.sh"
fi
