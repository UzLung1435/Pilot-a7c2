#!/usr/bin/env bash
set -euo pipefail
root=$(cd "$(dirname "$0")/../.." && pwd)
mod="$root/modules/lcdcal"
source "$mod/tools/build_ap.sh"
source "$mod/tools/build_cp.sh"
dir=$(mktemp -d "${TMPDIR:-/tmp}/pilot-lcdcal.XXXXXX")
trap 'rm -rf "$dir"' EXIT
build_lcdcal_cp "$dir"
out=${1:-$root/build/pilot_lcdcal.so}
# Reuse the CP data-cache helper at link time. No video_modes plugin is needed.
build_lcdcal_ap "$out" pilot_lcdcal.so \
    -I"$dir" -I"$root/modules/menu_ui" "$mod/src/lcdcal.c" "$root/modules/video_modes/video_mode_patches.c"

header=$(readelf -h "$out")
dynamic=$(readelf -d "$out")
symbols=$(readelf --dyn-syms -W "$out")
grep -q AArch64 <<<"$header"
if grep -q TEXTREL <<<"$dynamic"; then
    echo "text relocation found in $out" >&2
    exit 1
fi
for symbol in pilot_module_init pilot_module_model_a6700 pilot_lcdcal_editing_v1; do
    if ! grep -Eq "GLOBAL +DEFAULT +[0-9]+ +$symbol$" <<<"$symbols"; then
        echo "missing export $symbol in $out" >&2
        exit 1
    fi
done
verify=("$PYTHON" "$root/tools/verify_module_release.py" lcdcal "$out")
if [[ -n ${PILOT_RELEASE_TAG:-} ]]; then
    "${verify[@]}" --release-tag "$PILOT_RELEASE_TAG"
else
    "${verify[@]}" --inspect
fi
