#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../../.."
mod=modules/lcdcal
bash "$mod/tests/run_localization.sh"
mkdir -p build/lcdcal-tests
out=$(mktemp -d build/lcdcal-tests/run.XXXXXX)
trap 'rm -rf "$out"' EXIT
source "$mod/tools/build_cp.sh"
build_lcdcal_cp "$out"
for name in calibration editor preview_failure sdb_panel display; do
    "${CC:-cc}" -std=gnu11 -Wall -Wextra -Werror -Isdk -Ipatch -Imodules/menu_ui \
        -Imodules/sdb -I"$out" "$mod/tests/test_$name.c" -o "$out/$name" -lm -pthread -ldl
    if [[ $name != display ]]; then "$out/$name"; fi
done
if [[ $# == 2 ]]; then
    "$PYTHON" "$mod/tests/test_vph.py" "$1"
    "$PYTHON" "$mod/tests/test_display.py" "$1" "$2" "$out/display"
elif [[ $# != 0 ]]; then
    echo "Usage: bash $0 [cpapp-b.bin panel-directory]" >&2
    exit 2
fi
