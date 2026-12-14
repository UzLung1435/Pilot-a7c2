#!/usr/bin/env bash
# Host test for pilot_a7c2_open_gate.c: camera memory is replaced by buffers
# built from the generated tables (see tests/host_test.c).  Runs on the PC,
# no camera, no USB, no /dev/mem.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)"
MOD="$ROOT/modules/a7c2_open_gate"
CC="${HOST_CC:-gcc}"
TMP="$(mktemp -d /tmp/aog-host-test.XXXXXX)"
trap 'rm -rf "$TMP"' EXIT

"$CC" -std=c11 -O1 -g -Wall -Wextra -Werror -DAOG_HOST_TEST -DPILOT_MODEL_A7C2 \
    -I "$ROOT/patch" -I "$ROOT/sdk" -I "$MOD" \
    "$MOD/pilot_a7c2_open_gate.c" "$MOD/dsq_menu.c" "$MOD/tests/host_test.c" \
    -o "$TMP/aog_host_test" -lpthread

"$TMP/aog_host_test"