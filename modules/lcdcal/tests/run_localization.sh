#!/usr/bin/env bash
# Host-only translation test; no camera firmware or cross-compiler needed.
set -euo pipefail
cd "$(dirname "$0")/../../.."
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT
"${CC:-cc}" -std=gnu11 -Wall -Wextra -Werror -rdynamic -Isdk -Ipatch \
    -Imodules/menu_ui modules/lcdcal/tests/test_localization.c -o "$out/localization" -ldl
"$out/localization"
