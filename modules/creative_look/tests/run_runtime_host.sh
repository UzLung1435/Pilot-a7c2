#!/usr/bin/env bash
# Host integration test of the real Creative Look runtime state machine against
# simulated CP RAM, AP windows and PilotFileApi with CP read/CAS fault injection.
# Runs on Linux (uses mmap/mprotect, /proc/self/maps and dlsym RTLD_DEFAULT stubs).
set -euo pipefail
MOD="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
ROOT="$(cd "$MOD/../.." && pwd)"
TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT

gcc -std=c11 -O2 -Wall -Wextra -Werror -DPILOT_MODEL_A7C2 \
    -I"$ROOT/patch" -I"$ROOT/sdk" -I"$ROOT/modules/menu_ui" -I"$MOD" \
    "$MOD/cl_core.c" "$MOD/tests/test_creative_look_runtime_host.c" \
    -Wl,--export-dynamic -lpthread -ldl -o "$TMP/test_cl_runtime"
"$TMP/test_cl_runtime"
