#!/usr/bin/env python3
"""Recompute the 4.39 CP patch spec for the recompiled (new EXEC_END) handler blob.

The 4.39 live header puts readonly-data at 0xC30000..0x10C7000, so
patch_handler.c uses EXEC_END=0x10C7000 instead of the 2.01 0x10C6B84.
Rebuilding widens the handler blob from 884 to 892 bytes; this script splices
it into the cave window, verifies the status page still sits after the blob,
and recomputes patched_sha256.
"""
from __future__ import annotations

import hashlib
import json
import struct
import sys
from pathlib import Path

from capstone import Cs, CS_ARCH_ARM, CS_MODE_THUMB

ROOT = Path(r"D:\Code\Sony_Cam_Compare")
PILOT = ROOT / "Pilot"
sys.path.insert(0, str(PILOT))
from tools.pilot_tool.spec import patch_image, validate_spec  # noqa: E402

BLOB = PILOT / "patch" / "cp" / "a7c2_uipc_v4_fw439" / "patch.bin"
OLD_BLOB = PILOT / "patch" / "cp" / "a7c2_uipc_v4" / "patch.bin"
IMAGE = ROOT / "work" / "a7c2-439-unpack" / "cpapp-b.bin"
SPEC = PILOT / "patch.a7c2-fw439.cp.json"
SPEC_COPY = ROOT / "work" / "a7c2-439-unpack" / "cp.fw439.json"
SELF_START, STATUS_VA, SELF_END = 0xC63EA4, 0xC64220, 0xC64240
NEW_END, OLD_END = 0x10C7000, 0x10C6B84


def sha(d):
    return hashlib.sha256(d).hexdigest()


def off(v):
    return int(v, 16) if isinstance(v, str) else int(v)


def mov32_pairs(blob, base):
    md = Cs(CS_ARCH_ARM, CS_MODE_THUMB)
    pending, out = {}, set()
    for ins in md.disasm(blob, base):
        if ins.mnemonic in ("movw", "mov.w", "movt") and "#" in ins.op_str:
            reg = ins.op_str.split(",")[0].strip()
            imm = int(ins.op_str.split("#")[1].split(",")[0].strip(), 0)
            if ins.mnemonic in ("movw", "mov.w"):
                pending[reg] = imm & 0xFFFF
            elif reg in pending:
                out.add((pending.pop(reg) | (imm << 16)) & 0xFFFFFFFF)
    return out


def main():
    blob, old = BLOB.read_bytes(), OLD_BLOB.read_bytes()
    print(f"handler blob: {len(blob)} B sha={sha(blob)[:16]} (2.01: {len(old)} B)")
    end = SELF_START + len(blob)
    assert end <= STATUS_VA and STATUS_VA + 0x20 <= SELF_END, \
        f"blob ends 0x{end:x}, status page 0x{STATUS_VA:x} would overlap"
    print(f"  cave 0x{SELF_START:x}..0x{end:x}, STATUS_VA 0x{STATUS_VA:x}, SELF_END 0x{SELF_END:x} OK")
    pairs_new, pairs_old = mov32_pairs(blob, SELF_START), mov32_pairs(old, SELF_START)
    print(f"  movw/movt 32-bit constants: {[hex(x) for x in sorted(pairs_new)]}")
    assert NEW_END in pairs_new and OLD_END not in pairs_new, "new EXEC_END constant missing"
    assert OLD_END in pairs_old, "2.01 reference blob no longer has the old constant"
    print(f"  EXEC_END {OLD_END:#x} -> {NEW_END:#x} verified in blob constants")
    print(f"  byte diff vs 2.01 blob: {sum(a != b for a, b in zip(blob, old))} of {min(len(blob), len(old))}")

    cp = json.loads(SPEC.read_text(encoding="utf-8-sig"))["cp"]["patch"]
    handler = next(p for p in cp["patches"] if p["id"] == "uipc-v4-handler")
    assert off(handler["offset"]) == 0xB5BEA4
    handler["before"] = bytes(len(blob)).hex()
    handler["after"] = blob.hex()
    cp["id"] = "a7c2-cp-uipc-v4-flag-b24-fw439-exec-window"

    image = IMAGE.read_bytes()
    assert sha(image) == cp["target"]["sha256"]
    for p in cp["patches"]:
        o = off(p["offset"])
        assert image[o:o + len(bytes.fromhex(p["before"]))] == bytes.fromhex(p["before"]), p["id"]
    patched_bytes = bytearray(image)
    for p in cp["patches"]:
        o = off(p["offset"])
        val = bytes.fromhex(p["after"])
        assert len(val) == len(bytes.fromhex(p["before"]))
        patched_bytes[o:o + len(val)] = val
    patched = bytes(patched_bytes)
    cp["target"]["patched_sha256"] = sha(patched)
    validate_spec(cp)
    assert patch_image(cp, image) == patched
    assert patch_image(cp, patched, restore=True) == image

    out = {"cp": {"patch": cp}}
    for path in (SPEC, SPEC_COPY):
        path.write_text(json.dumps(out, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
        print(f"wrote {path}")
    print(f"  patched sha: {cp['target']['patched_sha256']}")
    print(f"  patches: {[(p['id'], len(bytes.fromhex(p['after']))) for p in cp['patches']]}")


if __name__ == "__main__":
    main()
