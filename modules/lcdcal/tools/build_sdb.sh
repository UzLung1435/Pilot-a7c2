#!/usr/bin/env bash
set -euo pipefail
root=$(cd "$(dirname "$0")/../../.." && pwd)
source "$root/modules/lcdcal/tools/build_ap.sh"
build_lcdcal_ap "${1:-$root/build/lcdcal-native/lcd_panel.so}" lcd_panel.so \
    -I"$root/modules/sdb" "$root/modules/lcdcal/tools/sdb_panel.c"
