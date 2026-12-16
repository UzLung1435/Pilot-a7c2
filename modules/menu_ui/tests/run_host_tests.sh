#!/usr/bin/env bash
# Host-side verification of the A7C II Menu UI re-port.
#   bash tests/run_host_tests.sh
#
# Runs: (1) the offset manifest replay against the real appFw.so,
#       (2) the backend host test in the safe default configuration,
#       (3) the backend host test with table correction enabled.
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
MODULE_DIR="$(cd "$HERE/.." && pwd)"
ROOT="$(cd "$MODULE_DIR/../.." && pwd)"
WORKSPACE="$(cd "$ROOT/.." && pwd)"
IMAGE="${PILOT_A7C2_APPFW:-$WORKSPACE/oldProjects/FlashDir/backup1/candidate/appFw.so}"
CC="${PILOT_HOST_CC:-cc}"
TMP="$(mktemp -d /tmp/pilot-menu-ui-host.XXXXXX)"
trap 'rm -rf "$TMP"' EXIT

echo "== 1/3 offset manifest =="
python3 "$MODULE_DIR/verify_a7c2_offsets.py" "$IMAGE"

for variant in default correction entry; do
    case "$variant" in
        correction)
            EXTRA="-DPILOT_A7C2_TABLE_CORRECTION"
            echo "== 3/4 backend host test (table correction) ==" ;;
        entry)
            EXTRA="-DPILOT_A7C2_RUNTIME_CACHE"
            echo "== 4/4 backend host test (runtime-cache direct entry) ==" ;;
        *)
            EXTRA=""
            echo "== 2/4 backend host test (default) ==" ;;
    esac
    # shellcheck disable=SC2086
    "$CC" -std=c11 -Wall -Wextra -Werror -DPILOT_MODEL_A7C2 $EXTRA \
        -I "$ROOT/patch" -I "$MODULE_DIR" \
        -o "$TMP/test-$variant" "$HERE/test_a7c2_backend.c" -ldl -lpthread
    "$TMP/test-$variant"
done

echo "== live menu host test (A7C II Live View overlay) =="
"$CC" -std=c11 -Wall -Wextra -Werror -DPILOT_MODEL_A7C2 \
    -I "$ROOT/patch" -I "$MODULE_DIR" \
    -o "$TMP/test-live" "$HERE/test_live_menu.c" -ldl -lpthread
"$TMP/test-live"

echo "ALL MENU_UI A7C2 HOST CHECKS PASSED"
