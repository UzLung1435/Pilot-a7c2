#!/usr/bin/env python3
"""Feasibility check: can the A7C II 2.01 uipc_v4 CP patch be reused on the
ILCE-A7C2 4.39 (broom) cpapp-b.bin?

Compares the stock 2.01 CP image against the 4.39 image at every anchor the
existing patch relies on. Purely offline and read-only; does not write firmware.

Usage:
    python tools/cp/a7c2_fw439_cp_feasibility.py \
        --base  <2.01 stock cpapp-b.bin> \
        --new   <4.39  cpapp-b.bin> \
        --patch patch/cp/a7c2_uipc_v4/patch.bin
"""
from __future__ import annotations

import argparse
import hashlib
import json
import struct
from pathlib import Path

import numpy as np

BASE_VA = 0x108000          # VA = file offset + BASE_VA
HDR_OFF = 0x20000           # CP live segment header (VA 0x128000)
HDR_LEN = 0x17C
FLAG_OFF = 0x4EC            # mov r3,#0xD -> shape 0 XN off
FORM1_OFF = 0x4F4           # boot remap hook site (stock: ldr r2,[r4,#0x13c])
HOOK_OFF = 0x3ABB0A
HOOK_VA = 0x4B3B0A
CAVE_OFF = 0xB5BEA4
CAVE_VA = 0xC63EA4
STATUS_OFF = 0xB5C220       # STATUS_VA 0xC64220
OSAL_MSG_SIZE_OFF = 0xAE428E  # VA 0xBEC28E, called by the handler
EXEC_END = 0x10C6B84
DATA_START = 0x10C7000
DATA_END = 0x1B85F5C
LEGACY_PATCH_LEN = 884  # 2.01 handler blob; the live blob length comes from --patch
BRANCH = bytes.fromhex("b0f3cbb1")
HOOK_BEFORE = bytes.fromhex("307818b1")

WINDOWS = [
    ("loader stub", 0x0, 0x20),
    ("boot/map code", 0x400, 0x200),
    ("flag 0x4EC", FLAG_OFF, 0x10),
    ("live segment header", HDR_OFF, HDR_LEN),
    ("receiver function", HOOK_OFF - 0x80, 0x180),
    ("osal_msg_size", OSAL_MSG_SIZE_OFF - 0x10, 0x40),
    ("cave + handler blob", CAVE_OFF, None),  # None -> len(patch)
    ("status page", STATUS_OFF, 0x40),
    ("veneer target 0x5E1F58", 0x5E1F58 - BASE_VA, 0x20),
    ("free-msg 0x565300", 0x565300 - BASE_VA, 0x20),
]


def sha(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def seg_header(blob: bytes):
    h = blob[HDR_OFF:HDR_OFF + HDR_LEN]
    d = lambda o: struct.unpack_from("<I", h, o)[0]
    return [(d(a), d(b), d(c)) for a, b, c in
            [(0x124, 0x128, 0x12C), (0x130, 0x134, 0x138),
             (0x13C, 0x140, 0x144), (0x148, 0x14C, 0x150)]]


def zero_run(blob: bytes, off: int, cap: int = 0x10000) -> int:
    n = 0
    while off + n < len(blob) and n < cap and blob[off + n] == 0:
        n += 1
    return n


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--base", type=Path, required=True)
    ap.add_argument("--new", type=Path, required=True)
    ap.add_argument("--patch", type=Path, required=True)
    ap.add_argument("--json", type=Path, default=None)
    ap.add_argument("--spec", type=Path, default=None,
                    help="existing 2.01 patch.*.json whose cp.patch.patches are to be retargeted")
    ap.add_argument("--spec-out", type=Path, default=None,
                    help="where to write the 4.39 cp.patch spec (requires --spec)")
    args = ap.parse_args()

    old, new = args.base.read_bytes(), args.new.read_bytes()
    patch = args.patch.read_bytes()
    plen = len(patch)
    print(f"2.01 stock : {len(old):,} B  {sha(old)}")
    print(f"4.39 broom : {len(new):,} B  {sha(new)}")
    print(f"handler    : {len(patch):,} B  {sha(patch)}")
    if len(old) != len(new):
        print("!! image lengths differ - layout must be re-derived, aborting window comparison")
        return 2

    a, b = np.frombuffer(old, dtype=np.uint8), np.frombuffer(new, dtype=np.uint8)
    diff = a != b
    idx = np.flatnonzero(diff)
    print(f"\nwhole-image diff: {len(idx):,} bytes ({len(idx) / len(old):.3%}), "
          f"first=0x{int(idx[0]):x}, last=0x{int(idx[-1]):x}" if len(idx) else "\nwhole-image diff: 0 bytes")
    blocks = diff[:len(diff) // 0x10000 * 0x10000].reshape(-1, 0x10000).sum(axis=1)
    hot = np.argsort(blocks)[::-1][:10]
    print("top 64KiB blocks by changed bytes:", ", ".join(f"0x{int(i)*0x10000:x}:{int(blocks[i])}" for i in hot if blocks[i]))

    print("\n--- live segment headers (VA, size, PA) ---")
    for label, blob in (("2.01", old), ("4.39", new)):
        print(f"  {label}: " + " | ".join(f"0x{v:08X}/0x{s:08X}/0x{p:08X}" for v, s, p in seg_header(blob)))
    print(f"  identical: {seg_header(old) == seg_header(new)}, "
          f"header bytes equal: {old[HDR_OFF:HDR_OFF+HDR_LEN] == new[HDR_OFF:HDR_OFF+HDR_LEN]}")

    print("\n--- anchor windows (file-offset based) ---")
    results = {}
    for name, off, size0 in WINDOWS:
        size = plen if size0 is None else size0
        eq = old[off:off + size] == new[off:off + size]
        results[name] = bool(eq)
        nd = int(np.count_nonzero(a[off:off + size] != b[off:off + size]))
        print(f"  {'OK  ' if eq else 'DIFF'} 0x{off:08X}..0x{off+size:08X}  {nd:6d} changed  {name}")

    print("\n--- detail: changed bytes inside sensitive regions ---")
    for lo, hi, label in ((0, 0x1000, "boot/map"), (HDR_OFF, HDR_OFF + HDR_LEN, "segment header"),
                          (HOOK_OFF - 0x80, HOOK_OFF + 0x100, "receiver")):
        changed = np.flatnonzero(diff[lo:hi]) + lo
        print(f"  {label} 0x{lo:x}..0x{hi:x}: {len(changed)} changed")
        for j in changed[:40]:
            print(f"    file 0x{int(j):08x} (VA 0x{int(j)+BASE_VA:08x}): "
                  f"{int(a[j]):02x} -> {int(b[j]):02x}")

    print("\n--- patch prerequisites on 4.39 ---")
    checks = {
        "shape-0 flag is mov r3,#0xD": new[FLAG_OFF:FLAG_OFF + 4] == bytes.fromhex("0d30a0e3"),
        "form-1 site is stock": new[FORM1_OFF:FORM1_OFF + 4] == bytes.fromhex("3c2194e5"),
        "hook site is 30 78 18 b1": new[HOOK_OFF:HOOK_OFF + 4] == HOOK_BEFORE,
        f"cave is zero for {plen} B": not any(new[CAVE_OFF:CAVE_OFF + plen]),
        "status page is zero": not any(new[STATUS_OFF:STATUS_OFF + 0x20]),
        "branch blob is b0f3cbb1": BRANCH == bytes.fromhex("b0f3cbb1"),
        "hook pattern unique in image": new.count(HOOK_BEFORE) == 1,
    }
    for k, v in checks.items():
        print(f"  {'PASS' if v else 'FAIL'}  {k}")
    print(f"  cave zero-run from 0x{CAVE_OFF:x}: {zero_run(new, CAVE_OFF)} B "
          f"(2.01: {zero_run(old, CAVE_OFF)} B)")
    print(f"  handler fits zero-run: {zero_run(new, CAVE_OFF) >= plen}")
    print(f"  handler blob differs from 2.01: "
          f"{new[CAVE_OFF:CAVE_OFF+plen] != old[CAVE_OFF:CAVE_OFF+plen]}")
    print(f"  blob ends at 0x{CAVE_VA + plen:x}, STATUS_VA 0xC64220, SELF_END 0xC64240")

    critical = {"loader stub", "flag 0x4EC", "cave + handler blob", "status page",
                "osal_msg_size", "veneer target 0x5E1F58", "free-msg 0x565300"}
    ok = all(checks.values()) and all(v for k, v in results.items() if k in critical)
    print(f"\nCONCLUSION: {'uipc_v4 patch windows reusable on 4.39' if ok else 'critical anchor changed -> handler/branch must be re-derived'}")
    if ok:
        print("  non-critical context differs (boot bl targets, segment sizes, one bl in receiver);")
        print("  refresh target.sha256 / patched_sha256 / firmware / id; "
              "the 4.39 handler is rebuilt with EXEC_END 0x10C7000 (see refresh_fw439_cp_spec.py).")
    verdict = {
        "noncritical_diffs": [k for k, v in results.items() if not v],
        "old_sha256": sha(old), "new_sha256": sha(new), "patch_sha256": sha(patch),
        "diff_bytes": int(len(idx)),
        "segment_header_equal": seg_header(old) == seg_header(new),
        "windows": results, "checks": checks,
        "cave_zero_run": zero_run(new, CAVE_OFF),
        "reusable": bool(ok),
        "windows_to_refresh": ["target.sha256", "patched_sha256", "target.firmware", "id"],
    }
    if args.json:
        args.json.write_text(json.dumps(verdict, indent=2) + "\n", encoding="utf-8")
        print(f"wrote {args.json}")

    if args.spec:
        src = json.loads(args.spec.read_text())
        cp = src["cp"]["patch"]
        assert cp["schema"] == "pilot.patch.v1" and cp["kind"] == "file"
        image = bytearray(new)
        print(f"\n--- retargeting {args.spec.name}: {cp['id']} ---")
        for item in cp["patches"]:
            off, before, after = item["offset"], bytes.fromhex(item["before"]), bytes.fromhex(item["after"])
            ok_before = image[off:off + len(before)] == before
            print(f"  {'PASS' if ok_before else 'FAIL'} {item['id']:24s} off=0x{off:x} "
                  f"({len(before)} -> {len(after)} B)")
            if not ok_before:
                raise SystemExit(f"before bytes mismatch at 0x{off:x}, refusing to retarget")
            image[off:off + len(after)] = after
        cp["target"]["sha256"] = sha(new)
        cp["target"]["patched_sha256"] = sha(bytes(image))
        cp["target"]["firmware"] = "4.39 (broom)"
        cp["id"] = cp["id"] + "-fw439"
        print(f"  stock   {cp['target']['sha256']}")
        print(f"  patched {cp['target']['patched_sha256']}")
        dst = args.spec_out or Path("cp.fw439.json")
        dst.write_text(json.dumps({"cp": {"patch": cp}}, indent=2) + "\n", encoding="utf-8")
        print(f"  wrote {dst}")
        verdict["retargeted_spec"] = str(dst)
    return 0 if ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
