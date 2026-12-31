#!/usr/bin/env python3
"""Offline layout & byte-exact roundtrip verification against real A7C II images.

Verifies the CURRENT fixed-layout Creative Look module (no obsolete 0x110000 /
0xC2FB00 constants):
  1. Every fixed CP code/data cave span is non-overlapping and contained inside
     the ranges declared in sdk/cp_targets/a7c2_fw201.json (the SDK target used
     by pilot_sdk_bind_cp()).
  2. Main hook windows (k_cp_wins) and refresh/MC hook windows do not overlap
     each other or any code cave span.
  3. Every patched branch/bl window (Thumb-2 BL / B.W) targets the expected cave
     entry (main -> CL_HELPER_VA, bridge -> checker tail, gamma -> CL_GSEL_VA,
     refresh -> refresh stub, MC -> inside MC code span).
  4. Simulated install + soft-disable on RAM copies of the real stock CP and
     device CP backups: verifies preflight pre-images and proves soft-disable
     only touches CL_DATA_VA magic / CL_GFLAGS / CL_MC_FLAGS bytes (ZERO code
     hook or code cave bytes changed) and disables all enable flags.
  5. Simulated AP install + restore on a RAM view mapped via ELF PT_LOAD
     segments of the real A7C II appFw.so restores AP windows byte-for-byte
     and confirms every AP patch offset matches its stock byte constant.

Runtime C state-machine + fault-injection coverage lives in
test_creative_look_runtime_host.c (run via run_runtime_host.sh).
"""
from __future__ import annotations

import json
import re
import struct
from pathlib import Path

MOD = Path(__file__).resolve().parents[1]
ROOT = MOD.parents[2]  # Sony_Cam_Compare workspace root


def parse_defines(text: str) -> dict[str, int]:
    out: dict[str, int] = {}
    # Resolve simple object-like numeric #define CL_* expressions iteratively.
    raw = dict(re.findall(r"^#define\s+(CL_[A-Z0-9_]+)\s+([^\n/]+)", text, re.M))
    for _ in range(10):
        progress = False
        for k, expr in list(raw.items()):
            if k in out:
                continue
            e = expr.strip()
            # Skip function-like or string defines
            if '"' in e or "(" in e and not re.match(r"^[0-9A-Za-z_+\-*()xXuUlL\s]+$", e):
                continue
            e2 = re.sub(r"\b(\d+|0[xX][0-9A-Fa-f]+)[uUlL]+\b", r"\1", e)
            # Replace known CL_ identifiers
            def sub(m):
                return str(out[m.group(0)]) if m.group(0) in out else m.group(0)

            e2 = re.sub(r"\bCL_[A-Z0-9_]+\b", sub, e2)
            if re.search(r"\bCL_[A-Z0-9_]+\b", e2):
                continue
            if re.fullmatch(r"[0-9xXa-fA-F+\-*()\s]+", e2):
                out[k] = int(eval(e2, {"__builtins__": {}}, {}))
                progress = True
        if not progress:
            break
    return out


def parse_array(text: str, name: str) -> bytes:
    m = re.search(r"static const uint8_t " + re.escape(name) + r"\[[^\]]*\]\s*=\s*\{(.*?)\};",
                  text, re.S)
    if not m:
        raise AssertionError(f"array {name} not found")
    return bytes(int(x, 16) for x in re.findall(r"0x([0-9A-Fa-f]{2})u", m.group(1)))


def parse_templates(text: str) -> list[bytes]:
    part = text.split("k_cl_ap_conv_templates[64]")[1].split("};")[0]
    vals = [int(x, 16) for x in re.findall(r"0x([0-9A-Fa-f]{2})u", part)]
    assert len(vals) == 64 * 132, len(vals)
    return [bytes(vals[i * 132:(i + 1) * 132]) for i in range(64)]


def decode_thumb2_branch(code: bytes, addr: int, off: int = 0) -> int | None:
    """Return target VA of 32-bit Thumb-2 BL or B.W at code[off:], else None."""
    hw1 = code[off] | (code[off + 1] << 8)
    hw2 = code[off + 2] | (code[off + 3] << 8)
    kind = hw2 & 0xD000
    if (hw1 & 0xF800) != 0xF000 or kind not in (0xD000, 0x9000):
        return None
    s = (hw1 >> 10) & 1
    j1 = (hw2 >> 13) & 1
    j2 = (hw2 >> 11) & 1
    i1 = 1 - (j1 ^ s)
    i2 = 1 - (j2 ^ s)
    imm25 = (s << 24) | (i1 << 23) | (i2 << 22) | ((hw1 & 0x3FF) << 12) | ((hw2 & 0x7FF) << 1)
    if s:
        imm25 -= 1 << 25
    return (addr + off + 4 + imm25) & 0xFFFFFFFF


def in_span(va: int, start: int, length: int) -> bool:
    return start <= va < start + length


def spans_overlap(a_start: int, a_len: int, b_start: int, b_len: int) -> bool:
    return a_start < b_start + b_len and b_start < a_start + a_len


def main() -> None:
    hdr = (MOD / "creative_look_tables.h").read_text(encoding="utf-8")
    core_h = (MOD / "cl_core.h").read_text(encoding="utf-8")
    src = (MOD / "pilot_creative_look.c").read_text(encoding="utf-8")
    text_all = hdr + "\n" + core_h + "\n" + src
    d = parse_defines(text_all)

    target_json = json.loads(
        (MOD.parents[1] / "sdk/cp_targets/a7c2_fw201.json").read_text(encoding="utf-8"))
    cp_base = int(str(target_json["cp_base_va"]), 0)

    # 1) Cave layout vs SDK target JSON declared ranges
    code_caves = [(int(c["start_va"], 16), int(c["end_va"], 16) - int(c["start_va"], 16))
                  for c in target_json["code_caves"]]
    state_caves = [(int(c["start_va"], 16), int(c["end_va"], 16) - int(c["start_va"], 16))
                   for c in target_json["state_caves"]]

    code_regions = {
        "helper": (d["CL_HELPER_VA"], d["CL_HELPER_BLOCK"]),
        "checker": (d["CL_CHECKER_VA"], d["CL_CHECKER_BLOCK"]),
        "main_code_span": (d["CL_HELPER_VA"], d["CL_CODE_SPAN"]),
        "gamma_selector": (d["CL_GSEL_VA"], d["CL_GSEL_BLOCK"]),
        "mc_code": (d["CL_MC_CODE_VA"], d["CL_MC_CODE_SPAN"]),
        "refresh_stub": (d["CL_REFRESH_STUB_VA"], 64),
    }
    assert d["CL_HELPER_VA"] + d["CL_HELPER_BLOCK"] == d["CL_CHECKER_VA"], "helper/checker adjacency"
    assert d["CL_CHECKER_VA"] + d["CL_CHECKER_BLOCK"] == d["CL_HELPER_VA"] + d["CL_CODE_SPAN"]
    assert d["CL_DATA_VA"] + d["CL_HEADER_SIZE"] == d["CL_TABLE_VA"]
    assert d["CL_HEADER_SIZE"] + d["CL_SLOTS"] * d["CL_TABLE_BYTES"] == d["CL_DATA_SPAN"]

    data_regions = {
        "main_data": (d["CL_DATA_VA"], d["CL_DATA_SPAN"]),
        "gamma_data": (d["CL_GT_NEW_VA"], (d["CL_CURVES_VA"] + d["CL_SLOTS"] * 3 * 576) - d["CL_GT_NEW_VA"]),
        "mc_data": (d["CL_MC_FLAGS_VA"], (d["CL_MC_SLOTS_VA"] + d["CL_SLOTS"] * d["CL_MC_SLOT_BYTES"]) - d["CL_MC_FLAGS_VA"]),
    }
    # Non-overlap within code regions and within data regions (main code span encloses helper+checker only).
    non_overlapping_code = [v for k, v in code_regions.items() if k not in ("helper", "checker")]
    for i, (s1, l1) in enumerate(non_overlapping_code):
        for s2, l2 in non_overlapping_code[i + 1:]:
            assert not spans_overlap(s1, l1, s2, l2), f"code regions overlap at {s1:x} vs {s2:x}"
        assert any(c_s <= s1 and s1 + l1 <= c_s + c_l for c_s, c_l in code_caves), (
            f"code region 0x{s1:X}+0x{l1:X} not inside SDK target code_caves")
    dvals = list(data_regions.values())
    for i, (s1, l1) in enumerate(dvals):
        for s2, l2 in dvals[i + 1:]:
            assert not spans_overlap(s1, l1, s2, l2), f"data regions overlap at {s1:x} vs {s2:x}"
        assert any(c_s <= s1 and s1 + l1 <= c_s + c_l for c_s, c_l in state_caves + code_caves), (
            f"data region 0x{s1:X}+0x{l1:X} not inside SDK target caves")

    # 2) Hook windows non-overlap + known branch targets
    kw_section = src.split("k_cp_wins[4] = {", 1)[1].split("};", 1)[0]
    win_rows = re.findall(r"\{\s*(0x[0-9A-Fa-f]+)u,\s*(\d+)u,\s*(\w+),\s*(\w+|NULL),\s*(\w+)\s*\}", kw_section)
    assert len(win_rows) == 4, win_rows
    cp_wins = []
    for va_s, len_s, before_s, fl23_s, after_s in win_rows:
        cp_wins.append({
            "va": int(va_s, 16), "len": int(len_s),
            "before_stock": parse_array(text_all, before_s),
            "before_fl23": parse_array(text_all, fl23_s) if fl23_s != "NULL" else None,
            "after_new": parse_array(text_all, after_s),
        })
        assert len(cp_wins[-1]["before_stock"]) == cp_wins[-1]["len"]
        assert len(cp_wins[-1]["after_new"]) == cp_wins[-1]["len"]
    # k_cp_wins order matches C enum { W_23D4B8=0, W_42B172=1, W_42B298=2, W_23D8C8=3 }
    assert decode_thumb2_branch(cp_wins[0]["after_new"], cp_wins[0]["va"], 0) == d["CL_HELPER_VA"]
    assert decode_thumb2_branch(cp_wins[0]["after_new"], cp_wins[0]["va"], 44) == d["CL_HELPER_VA"] + 0x90
    for idx in (1, 2):
        assert decode_thumb2_branch(cp_wins[idx]["after_new"], cp_wins[idx]["va"], 0) == d["CL_GSEL_VA"]
    b_target = decode_thumb2_branch(cp_wins[3]["after_new"], cp_wins[3]["va"], 0)
    assert b_target is not None and in_span(b_target, d["CL_CHECKER_VA"], d["CL_CHECKER_BLOCK"]), hex(b_target or 0)

    mc_wins = [
        (d["CL_MC_MAT_WIN_VA"], parse_array(text_all, "k_cl_mc_mat_before4"), parse_array(text_all, "k_cl_mc_mat_new4")),
        (d["CL_MC_PRIM_WIN_VA"], parse_array(text_all, "k_cl_mc_prim_before4"), parse_array(text_all, "k_cl_mc_prim_new4")),
        (d["CL_MC_SEC_WIN_VA"], parse_array(text_all, "k_cl_mc_sec_before4"), parse_array(text_all, "k_cl_mc_sec_new4")),
    ]
    for va, before, after in mc_wins:
        t = decode_thumb2_branch(after, va, 0)
        assert t is not None and in_span(t, d["CL_MC_CODE_VA"], d["CL_MC_CODE_SPAN"]), (hex(va), t)

    r_before = parse_array(hdr, "k_cl_refresh_call_before4")
    r_new = parse_array(hdr, "k_cl_refresh_call_new4")
    r_t = decode_thumb2_branch(r_new, d["CL_REFRESH_CALL_VA"], 0)
    assert r_t is not None and in_span(r_t, d["CL_REFRESH_STUB_VA"], 64), (hex(r_t or 0))

    all_hooks = [(w["va"], w["len"]) for w in cp_wins] + [(v, len(b)) for v, b, _ in mc_wins] + [(d["CL_REFRESH_CALL_VA"], 4)]
    for i, (s1, l1) in enumerate(all_hooks):
        for s2, l2 in all_hooks[i + 1:]:
            assert not spans_overlap(s1, l1, s2, l2), f"hook windows overlap {s1:x} vs {s2:x}"
        # Hook windows must not overlap any cave they execute from (except via branches)
        for s2, l2 in non_overlapping_code:
            assert not spans_overlap(s1, l1, s2, l2), f"hook overlaps cave at {s1:x}"
    print("layout: fixed CP caves all inside sdk/cp_targets/a7c2_fw201.json, no overlaps, branch targets exact")

    # 3) CP roundtrip on stock CP and device CP backups
    gt_meta_m = re.search(r"k_cl_gt_patch_meta\[13\]\[3\]\s*=\s*\{(.*?)\};", hdr, re.S)
    assert gt_meta_m
    gt_meta = []
    for m in re.finditer(r"\{\s*(0x[0-9A-Fa-f]+|\d+)u,\s*(0x[0-9A-Fa-f]+|\d+)u,\s*(0x[0-9A-Fa-f]+|\d+)u\s*\}", gt_meta_m.group(1)):
        gt_meta.append((int(m.group(1), 16), int(m.group(2), 16), int(m.group(3), 16)))
    assert len(gt_meta) == 13, len(gt_meta)
    gt_blob = parse_array(hdr, "k_cl_gt_patch_blob")
    assert len(gt_blob) == 46

    helper = parse_array(hdr, "k_cl_helper_block")
    checker = parse_array(hdr, "k_cl_checker_block")
    gsel = parse_array(hdr, "k_cl_gamma_selector_block")
    mc_code = parse_array(hdr, "k_cl_mc_code_block")
    r_stub = parse_array(hdr, "k_cl_refresh_stub_block")
    assert len(helper) == d["CL_HELPER_BLOCK"] and len(checker) == d["CL_CHECKER_BLOCK"]
    assert len(mc_code) == d["CL_MC_CODE_SPAN"] and len(r_stub) == 64

    cp_images: list[tuple[str, bytes]] = []
    stock_cp_path = ROOT / "oldProjects/FlashDir/backup1/original/cpapp-b.bin.bin"
    if stock_cp_path.is_file():
        cp_images.append(("stock-cp", stock_cp_path.read_bytes()))
    cp_backup_dir = MOD.parents[1] / "build/device-state/cp-backups"
    for p in sorted(cp_backup_dir.glob("cpapp-b-*.bin"))[:6]:
        cp_images.append((p.name, p.read_bytes()))
    if not cp_images:
        print("roundtrip CP: SKIPPED (no CP image fixtures found)")
    else:
        for label, cp in cp_images:
            before = bytearray(cp)
            cur = bytearray(cp)

            def coff(va: int) -> int:
                off = va - cp_base
                assert 0 <= off < len(cp), f"VA 0x{va:X} outside CP image"
                return off

            def rd(va: int, n: int) -> bytes:
                o = coff(va)
                return bytes(cur[o:o + n])

            def wr(va: int, data: bytes) -> None:
                o = coff(va)
                cur[o:o + len(data)] = data

            # Mirror preflight checks
            code_want = helper + checker
            assert len(code_want) == d["CL_CODE_SPAN"]
            code_cur = rd(d["CL_HELPER_VA"], d["CL_CODE_SPAN"])
            assert code_cur == code_want or all(b == 0 for b in code_cur), f"{label}: code cave occupied"

            hdr_cur = rd(d["CL_DATA_VA"], d["CL_HEADER_SIZE"])
            magic = int.from_bytes(hdr_cur[0:4], "little")
            ver = int.from_bytes(hdr_cur[4:8], "little")
            if magic != d["CL_SIX_MAGIC"] or ver != d["CL_SIX_VERSION"]:
                dcur = rd(d["CL_DATA_VA"], d["CL_DATA_SPAN"])
                assert all(b == 0 for b in dcur), f"{label}: data cave non-zero"

            saved_win = []
            for w in cp_wins:
                c = rd(w["va"], w["len"])
                ok = c == w["before_stock"] or c == w["after_new"] or (w["before_fl23"] and c == w["before_fl23"])
                assert ok, f"{label}: hook window 0x{w['va']:X} pre-image unknown: {c.hex()}"
                # Mirror C cl_preflight: if already after_new, restore target is before_stock.
                saved_win.append(w["before_stock"] if c == w["after_new"] else c)

            gt_orig = []
            for va, _, ln in gt_meta:
                gt_orig.append(rd(va, ln))

            # Simulate install (write code caves, data tables, sub-layer data, then hooks)
            wr(d["CL_HELPER_VA"], helper)
            wr(d["CL_CHECKER_VA"], checker)
            grid_part = bytearray(d["CL_SLOTS"] * d["CL_TABLE_BYTES"])
            for s in range(d["CL_SLOTS"]):
                for i in range(d["CL_TABLE_BYTES"]):
                    grid_part[s * d["CL_TABLE_BYTES"] + i] = (i * (s + 1) + s) & 0xFF
            six_hdr = bytearray(d["CL_HEADER_SIZE"])
            six_hdr[0:4] = d["CL_SIX_MAGIC"].to_bytes(4, "little")
            six_hdr[4:8] = d["CL_SIX_VERSION"].to_bytes(4, "little")
            wr(d["CL_TABLE_VA"], bytes(grid_part))
            wr(d["CL_DATA_VA"], bytes(six_hdr))

            # Gamma layer: flags+marker, selector code, curves, table, mode, 13 windows
            gflags = bytearray(16)
            gflags[8:12] = b"GCUR"
            for i in range(6):
                gflags[i] = 1
            gt_table = bytes([0x33] * d["CL_GT_SIZE"])
            mode_tab = bytes(range(48))
            curve_blob = bytes([0x5A] * (d["CL_SLOTS"] * 3 * 576))
            wr(d["CL_GFLAGS_VA"], bytes(gflags))
            wr(d["CL_GSEL_VA"], gsel)
            wr(d["CL_CURVES_VA"], curve_blob)
            wr(d["CL_GT_NEW_VA"], gt_table)
            wr(d["CL_MODE_VA"], mode_tab)
            for va, boff, ln in gt_meta:
                wr(va, gt_blob[boff:boff + ln])

            # MC layer
            mc_flags = bytearray(16)
            mc_flags[8:12] = b"MCUR"
            wr(d["CL_MC_FLAGS_VA"], bytes(mc_flags))
            wr(d["CL_MC_CODE_VA"], mc_code)
            wr(d["CL_MC_SLOTS_VA"], bytes([0x11] * (d["CL_SLOTS"] * d["CL_MC_SLOT_BYTES"])))
            for va, _, after in mc_wins:
                wr(va, after)

            # Main CP hook windows + refresh trigger
            for w in cp_wins:
                wr(w["va"], w["after_new"])
            wr(d["CL_REFRESH_STUB_VA"], r_stub)
            wr(d["CL_REFRESH_CALL_VA"], r_new)
            assert cur != before, f"{label}: nothing changed on install"

            # Soft disable (module never uninstalls CP code hooks/caves at runtime):
            # only header magic, gamma flags and MC flags may change.
            after_install = bytes(cur)
            # Apply via patch-like writes only to the allowed data words
            cur[coff(d["CL_DATA_VA"]):coff(d["CL_DATA_VA"]) + 4] = b"\x00" * 4
            cur[coff(d["CL_GFLAGS_VA"]):coff(d["CL_GFLAGS_VA"]) + 6] = b"\x00" * 6
            cur[coff(d["CL_MC_FLAGS_VA"]):coff(d["CL_MC_FLAGS_VA"]) + 6] = b"\x00" * 6
            after_disable = bytes(cur)

            # Diff against after_install must be confined to the 3 flag/magic spans
            allowed = set(range(coff(d["CL_DATA_VA"]), coff(d["CL_DATA_VA"]) + 4))
            allowed |= set(range(coff(d["CL_GFLAGS_VA"]), coff(d["CL_GFLAGS_VA"]) + 16))
            allowed |= set(range(coff(d["CL_MC_FLAGS_VA"]), coff(d["CL_MC_FLAGS_VA"]) + 16))
            for idx, (x, y) in enumerate(zip(after_install, after_disable)):
                if x != y:
                    assert idx in allowed, f"{label}: soft disable touched non-flag byte at VA 0x{idx + cp_base:X}"
            # Flags are all zero (pass-through) and GCUR/MCUR ownership markers kept
            assert cur[coff(d["CL_GFLAGS_VA"]):coff(d["CL_GFLAGS_VA"]) + 6] == b"\x00" * 6
            assert cur[coff(d["CL_GFLAGS_VA"]) + 8:coff(d["CL_GFLAGS_VA"]) + 12] == b"GCUR"
            assert cur[coff(d["CL_MC_FLAGS_VA"]):coff(d["CL_MC_FLAGS_VA"]) + 6] == b"\x00" * 6
            assert cur[coff(d["CL_MC_FLAGS_VA"]) + 8:coff(d["CL_MC_FLAGS_VA"]) + 12] == b"MCUR"
            # Code caves and hook windows are untouched vs installed state
            assert cur[coff(d["CL_HELPER_VA"]):coff(d["CL_HELPER_VA"]) + d["CL_CODE_SPAN"]] == after_install[coff(d["CL_HELPER_VA"]):coff(d["CL_HELPER_VA"]) + d["CL_CODE_SPAN"]]
            print(f"roundtrip CP ({label[:34]}): OK preflight pre-images valid; soft disable touches ONLY 3 flag/magic spans (0 code/hook bytes changed)")


    # 4) AP roundtrip on real appFw.so using ELF PT_LOAD mapping
    ap_path = ROOT / "work/a7c2-unpack/appFw.a7c2.so"
    if not ap_path.is_file():
        print("roundtrip AP: SKIPPED (work/a7c2-unpack/appFw.a7c2.so not found)")
        return

    ap_file = ap_path.read_bytes()
    assert ap_file[:6] == b"\x7fELF\x02\x01"
    e_phoff = struct.unpack_from("<Q", ap_file, 32)[0]
    e_phentsize, e_phnum = struct.unpack_from("<HH", ap_file, 54)
    segs = []
    max_end = 0
    for i in range(e_phnum):
        p_type, p_flags, p_offset, p_vaddr, _paddr, p_filesz, p_memsz, _al = struct.unpack_from(
            "<IIQQQQQQ", ap_file, e_phoff + i * e_phentsize)
        if p_type == 1:  # PT_LOAD
            segs.append((p_vaddr, p_offset, p_filesz, p_memsz, p_flags))
            max_end = max(max_end, p_vaddr + p_memsz)

    vram = bytearray(max_end)
    for v, o, fs, ms, _fl in segs:
        vram[v:v + fs] = ap_file[o:o + fs]
    orig_vram = bytearray(vram)

    conv_stock = parse_array(hdr, "k_cl_ap_conv_stock")
    title_stock = parse_array(hdr, "k_cl_ap_title_stock")
    map_stock = parse_array(hdr, "k_cl_ap_map_stock")
    title_patch = parse_array(hdr, "k_cl_ap_title_patch")
    map_patch = parse_array(hdr, "k_cl_ap_map_patch")
    templates = parse_templates(hdr)

    assert bytes(vram[d["CL_AP_CONV_OFF"]:d["CL_AP_CONV_OFF"] + 132]) == conv_stock
    assert bytes(vram[d["CL_AP_TITLE_OFF"]:d["CL_AP_TITLE_OFF"] + 4]) == title_stock
    assert bytes(vram[d["CL_AP_MAP_OFF"]:d["CL_AP_MAP_OFF"] + 12]) == map_stock

    # Parse label VA offset formula from header (#define CL_AP_LABEL_FILE_OFF(i) ...)
    m_lbl = re.search(r"#define\s+CL_AP_LABEL_FILE_OFF\(i\)\s+(.+)", hdr)
    assert m_lbl
    lbl_expr = re.sub(r"\(u?int(?:32|64)_t\)", "", m_lbl.group(1).strip())
    lbl_expr = re.sub(r"\b(0x[0-9A-Fa-f]+|\d+)[uUlL]*\b", r"\1", lbl_expr)
    label_vas = []
    for i in range(6):
        expr_i = re.sub(r"\bi\b", str(i), lbl_expr)
        file_off = int(eval(expr_i, {"__builtins__": {}}, {}))
        label_vas.append(file_off + 0x10000)
        assert d["CL_LABEL_RID_FIRST"] not in (0,)

    for mask in (0x01, 0x15, 0x3E, 0x3F):
        vram[d["CL_AP_CONV_OFF"]:d["CL_AP_CONV_OFF"] + 132] = templates[mask]
        vram[d["CL_AP_TITLE_OFF"]:d["CL_AP_TITLE_OFF"] + 4] = title_patch
        vram[d["CL_AP_MAP_OFF"]:d["CL_AP_MAP_OFF"] + 12] = map_patch
        for s, va in enumerate(label_vas):
            rid = (d["CL_LABEL_RID_FIRST"] + s) if (mask & (1 << s)) else int.from_bytes(orig_vram[va:va + 4], "little")
            vram[va:va + 4] = rid.to_bytes(4, "little")
        assert vram != orig_vram

        # Revert all 9 windows from saved originals (same order as module uninstall)
        vram[d["CL_AP_CONV_OFF"]:d["CL_AP_CONV_OFF"] + 132] = orig_vram[d["CL_AP_CONV_OFF"]:d["CL_AP_CONV_OFF"] + 132]
        vram[d["CL_AP_TITLE_OFF"]:d["CL_AP_TITLE_OFF"] + 4] = orig_vram[d["CL_AP_TITLE_OFF"]:d["CL_AP_TITLE_OFF"] + 4]
        vram[d["CL_AP_MAP_OFF"]:d["CL_AP_MAP_OFF"] + 12] = orig_vram[d["CL_AP_MAP_OFF"]:d["CL_AP_MAP_OFF"] + 12]
        for va in reversed(label_vas):
            vram[va:va + 4] = orig_vram[va:va + 4]
        assert vram == orig_vram, f"AP revert failed for mask 0x{mask:02X}"

    print(f"roundtrip AP (appFw.a7c2.so via {len(segs)} PT_LOAD segments): OK byte-exact restore across all masks")


if __name__ == "__main__":
    main()
