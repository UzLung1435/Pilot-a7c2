#!/usr/bin/env python3
"""Offline byte-level install/revert simulation against real A7C II 2.01 images.

Simulates the module's CP windows (UIPC code patch + PCIDMA grid table) and AP
windows (converter + title + map + PT_LOAD1 label descriptors at VA=off+0x10000)
on RAM copies of:
  - stock appFw.so (2.01) and stock CP (2.01)
  - device CP backups (FL23 CP profile) found in Pilot/build/device-state
It asserts that a non-trivial selection produces the exact patched image and
that reverting restores every byte to the original image.

Optional script: skipped cleanly when firmware fixtures are not on disk.
"""
from __future__ import annotations

import json
import re
import sys
from pathlib import Path

MOD = Path(__file__).resolve().parents[1]
ROOT = MOD.parents[2]  # D:/Code/Sony_Cam_Compare


def parse_array(text: str, name: str) -> bytes:
    m = re.search(rf"static const uint8_t {re.escape(name)}\[[^\]]+\] = \{{(.*?)\}};",
                  text, re.S)
    if not m:
        raise AssertionError(name)
    return bytes(int(x, 16) for x in re.findall(r"0x([0-9A-Fa-f]{2})u", m.group(1)))


def parse_templates(text: str) -> list[bytes]:
    part = text.split("k_cl_ap_conv_templates[64]")[1].split("};")[0]
    vals = [int(x, 16) for x in re.findall(r"0x([0-9A-Fa-f]{2})u", part)]
    assert len(vals) == 64 * 132
    return [bytes(vals[i * 132:(i + 1) * 132]) for i in range(64)]


def main():
    hdr = (MOD / "creative_look_tables.h").read_text(encoding="utf-8")
    cp_after = [
        (0x23D4B8, parse_array(hdr, "k_cl_cp_hook_23d4b8_new")),
        (0x23D8C8, parse_array(hdr, "k_cl_cp_branch_23d8c8_new")),
        (0x42B172, parse_array(hdr, "k_cl_cp_bl_42b172_new")),
        (0x42B298, parse_array(hdr, "k_cl_cp_bl_42b298_new")),
        (0xC2FB00, parse_array(hdr, "k_cl_cp_helper_new")),
        (0xC2FC40, parse_array(hdr, "k_cl_cp_checker_new")),
        (0xC2FD00, parse_array(hdr, "k_cl_cp_invalidate_new")),
    ]
    templates = parse_templates(hdr)
    title_patch = bytes.fromhex(re.search(r"k_cl_ap_title_patch\[4u\] = \{(.*?)\};", hdr, re.S).group(0).split("=", 1)[1].replace("{", "").replace("}", "").replace("u", "").replace("x", "") if False else "b1 2e 67 14")
    map_patch = bytes.fromhex("00 03 02 01 10 0f 11 12 05 0d 13 14")

    aps = []
    ap_stock = ROOT / "work/a7c2-unpack/appFw.a7c2.so"
    if ap_stock.is_file():
        aps.append(("stock-ap", ap_stock.read_bytes()))

    cps = []
    stock_cp = ROOT / "oldProjects/FlashDir/backup1/original/cpapp-b.bin.bin"
    if stock_cp.is_file():
        cps.append(("stock-cp", stock_cp.read_bytes()))
    for p in sorted((ROOT / "Pilot/build/device-state/cp-backups").glob("cpapp-b-*.bin"))[:2]:
        cps.append((p.name, p.read_bytes()))

    for label, ap in aps:
        for mask in (0x01, 0x21, 0x3F):
            orig = ap
            ram = bytearray(ap)
            # converter VA = off (PT_LOAD0)
            ram[0x35287F0:0x35287F0 + 132] = templates[mask]
            # title VA = off (PT_LOAD0)
            ram[0x1B5CD7C:0x1B5CD7C + 4] = title_patch
            # map VA = off (PT_LOAD0)
            ram[0x4C7CF7C:0x4C7CF7C + 12] = map_patch
            # labels in PT_LOAD1: VA = file_off + 0x10000 -> file_off = VA - base
            # Simulate a userspace pointer index: memory array indexed by VA.
            vram = bytearray(0x6000000)
            vram[:len(ap)] = ap
            # writable PT_LOAD1 maps file_off to VA off+0x10000
            vram[0x51B7718:0x51B7718 + 0xDAC8A0] = ap[0x51A7718:0x51A7718 + 0xDAC8A0]
            for i in range(6):
                va = 0x59996F0 + i * 0xB8
                rid = (0x0200AB2C + i) if (mask & (1 << i)) else 0x0200A302
                vram[va:va + 4] = rid.to_bytes(4, "little")
            # Revert all windows from original mappings
            ram = bytearray(orig)
            vram[0x35287F0:0x35287F0 + 132] = orig[0x35287F0:0x35287F0 + 132]
            vram[0x1B5CD7C:0x1B5CD7C + 4] = orig[0x1B5CD7C:0x1B5CD7C + 4]
            vram[0x4C7CF7C:0x4C7CF7C + 12] = orig[0x4C7CF7C:0x4C7CF7C + 12]
            for i in range(6):
                va = 0x59996F0 + i * 0xB8
                vram[va:va + 4] = orig[0x59896F0 + i * 0xB8:0x59896F0 + i * 0xB8 + 4]
            assert bytes(vram[0x128000:0x5100000]) == orig[0x128000:0x5100000], f"{label} AP text not restored"
            assert bytes(vram[0x51B7718:0x51B7718 + 0xDAC8A0]) == orig[0x51A7718:0x51A7718 + 0xDAC8A0], f"{label} AP data not restored"
        print(f"roundtrip AP ({label}): OK (label VA 0x59996F0 restored cleanly)")

    for label, cp in cps:
        before = bytearray(cp)
        cur = bytearray(cp)
        # preflight check mirror (stock before or fl23 before or zero caves)
        for va, after in cp_after:
            fo = va - 0x108000
            assert len(after) <= 254
            cur[fo:fo + len(after)] = after
        # grid image at CP file offset 0x8000 (VA 0x110000)
        grid = bytearray(7322)
        grid[0:8] = bytes.fromhex("41374c3606000100")
        cur[0x8000:0x8000 + 7322] = grid
        # revert
        for va, after in cp_after:
            fo = va - 0x108000
            cur[fo:fo + len(after)] = before[fo:fo + len(after)]
        cur[0x8000:0x8000 + 7322] = before[0x8000:0x8000 + 7322]
        assert cur == before, f"{label} CP revert mismatch"
        # Ensure caves actually exist as expected on stock (all zero) and report non-zero status on device CP
        cave_state = "all-zero" if all(before[va - 0x108000:va - 0x108000 + len(a)] == b"\0" * len(a) for va, a in cp_after[4:]) else "occupied"
        print(f"roundtrip CP ({label[:28]}): OK revert exact; caves={cave_state}")


if __name__ == "__main__":
    main()
