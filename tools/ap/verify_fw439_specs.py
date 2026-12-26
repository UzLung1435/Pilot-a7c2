#!/usr/bin/env python3
"""Offline round-trip verification of both 4.39 (broom) patch specs."""
from __future__ import annotations

import hashlib
import json
import sys
from pathlib import Path

ROOT = Path(r"D:\Code\Sony_Cam_Compare")
PILOT = ROOT / "Pilot"
sys.path.insert(0, str(PILOT))
from tools.pilot_tool.spec import patch_image, validate_spec  # noqa: E402

CASES = [
    ("AP", PILOT / "patch.a7c2-fw439.image.json",
     ROOT / "work" / "a7c2-439-unpack" / "appFw.so"),
    ("CP", PILOT / "patch.a7c2-fw439.cp.json",
     ROOT / "work" / "a7c2-439-unpack" / "cpapp-b.bin"),
]


def sha(d):
    return hashlib.sha256(d).hexdigest()


def main():
    ok = True
    for tag, spec_path, image_path in CASES:
        spec = json.loads(spec_path.read_text(encoding="utf-8-sig"))
        if "cp" in spec:
            spec = spec["cp"]["patch"]
        validate_spec(spec)
        base = image_path.read_bytes()
        assert sha(base) == spec["target"]["sha256"], f"{tag}: baseline sha mismatch"
        assert len(base) == spec["target"]["size_bytes"], f"{tag}: baseline size mismatch"
        patched = patch_image(spec, base)
        assert sha(patched) == spec["target"]["patched_sha256"], f"{tag}: patched sha mismatch"
        assert patch_image(spec, patched, restore=True) == base, f"{tag}: restore mismatch"
        print(f"{tag}: validate_spec OK, apply/restore OK, {len(spec['patches'])} patches, "
              f"patched sha {spec['target']['patched_sha256'][:16]}...")
    print("both 4.39 specs verified offline (no body test)")
    return 0 if ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
