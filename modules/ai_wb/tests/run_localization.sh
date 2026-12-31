#!/usr/bin/env bash
set -euo pipefail
MOD="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT

"${HOST_CC:-cc}" -std=c11 -D_GNU_SOURCE -O2 -Wall -Wextra -Werror \
    -Wno-unused-function -pthread "$MOD/tests/test_localization.c" \
    -ldl -o "$TMP/test_localization"
"$TMP/test_localization"

python3 - "$MOD/config.json" <<'PY'
import json
import sys
from pathlib import Path

raw = Path(sys.argv[1]).read_text(encoding="utf-8")
data = json.loads(raw)
for lang in ("en", "zh", "de"):
    for field in ("title", "description"):
        assert data[f"{field}_{lang}"].strip()
assert data["title"] == data["title_en"]
assert data["description"] == data["description_en"]
assert data["title_de"] == "KI-Weißabgleich (experimentell)"
assert "Weißabgleich" in data["description_de"]
print("AI WB metadata: UTF-8 en/zh/de and default English OK")
PY
