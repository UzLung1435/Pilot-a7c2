#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../../.."
if [[ $# == 0 ]]; then
    exec python3 tools/sdb.py discover
fi
if [[ -z ${SDB_TOKEN:-} ]]; then
    SDB_TOKEN=$(cat "$HOME/.config/pilot/a6700-sdb.token")
    export SDB_TOKEN
fi
[[ -n "$SDB_TOKEN" ]] || exit 1
host=$1
client=(python3 tools/sdb.py "$host")
case "${2:-status}" in
    load) "${client[@]}" mod load lcd_panel build/lcdcal-native/lcd_panel.so
          "${client[@]}" mod call lcd_panel status ;;
    sample|status) "${client[@]}" mod call lcd_panel status ;;
    unload) "${client[@]}" mod unload lcd_panel ;;
    ping) "${client[@]}" ping ;;
    log) mkdir -p build/lcdcal-native
         "${client[@]}" pull sd:/pilot/modules/pilot_lcdcal/module.log build/lcdcal-native/module.log
         tail -30 build/lcdcal-native/module.log ;;
    *) echo "Usage: bash $0 [camera-ip [ping|load|sample|status|log|unload]]" >&2; exit 2 ;;
esac
