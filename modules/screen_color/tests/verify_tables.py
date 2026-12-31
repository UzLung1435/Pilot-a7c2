#!/usr/bin/env python3
"""Offline verification of screen_color_tables.h against jackZhou + stock CP bytes.

Run with Python 3.10 (has capstone 5 and keystone):
    python3.10 modules/screen_color/tests/verify_tables.py
"""
from __future__ import annotations

import argparse
import importlib
import re
import struct
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
MOD = HERE.parent
ROOT = MOD.parents[1]
DEFAULT_CP = ROOT / "build" / "cpapp-b.a7c2-patched.bin"
DEFAULT_SRC = ROOT.parent / "jackZhou-a7c2-tools" / "src" / "looks"


def model(src: Path):
    sys.path.insert(0, str(src))
    return (importlib.import_module("looktool.screencolor"),
            importlib.import_module("looktool.screencolormenu"))


def section(text: str, name: str) -> str:
    m = re.search(r"static const \w+ " + re.escape(name) + r"(?:\[[^\]]*\])+ = \{(.*?)\n\};",
                  text, re.S)
    assert m, name
    return m.group(1)


def hex_array(text: str, name: str) -> bytes:
    m = re.search(r"static const uint8_t " + re.escape(name) + r"(?:\[[^\]]*\])+ = \{(.*?)\};",
                  text, re.S)
    assert m, name
    return bytes(int(x, 16) for x in re.findall(r"0x([0-9A-Fa-f]{2})u", m.group(1)))


def blocks(text: str, name: str):
    rows = re.findall(r"\{ ((?:0x[0-9A-Fa-f]{2}u,?\s*)+)\}", section(text, name))
    return [bytes(int(x, 16) for x in re.findall(r"0x([0-9A-Fa-f]{2})u", r)) for r in rows]


def hook_table(text: str, name: str):
    rows = re.findall(r"\{ (0x[0-9A-Fa-f]{8}u), \{((?:0x[0-9A-Fa-f]{2}u,?\s*){4})\},"
                      r" \{((?:0x[0-9A-Fa-f]{2}u,?\s*){4})\}, \"(\w+)\" \}", section(text, name))
    pack = lambda s: bytes(int(x, 16) for x in re.findall(r"0x([0-9A-Fa-f]{2})u", s))
    return [(int(va.rstrip("u"), 16), pack(st), pack(pa), kind) for va, st, pa, kind in rows]


def context_table(text: str, name: str):
    rows = re.findall(r"\{ (0x[0-9A-Fa-f]{8}u), (\d+)u, \{((?:0x[0-9A-Fa-f]{2}u,?\s*)+)\} \}",
                      section(text, name))
    return [(int(va.rstrip("u"), 16), int(sz),
             bytes(int(x, 16) for x in re.findall(r"0x([0-9A-Fa-f]{2})u", data)))
            for va, sz, data in rows]


def bl_target(pc: int, raw: bytes) -> int:
    h1, h2 = struct.unpack("<HH", raw)
    s, j1, j2 = (h1 >> 10) & 1, (h2 >> 13) & 1, (h2 >> 11) & 1
    i1, i2 = (~j1 ^ s) & 1, (~j2 ^ s) & 1
    imm = (s << 24) | (i1 << 23) | (i2 << 22) | ((h1 & 0x3FF) << 12) | ((h2 & 0x7FF) << 1)
    if s:
        imm -= 1 << 25
    return pc + 4 + imm


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--cp", type=Path, default=DEFAULT_CP)
    ap.add_argument("--jackzhou-src", type=Path, default=DEFAULT_SRC)
    args = ap.parse_args()

    sc, menu = model(args.jackzhou_src)
    sys.path.insert(0, str(MOD))
    import gen_tables as gt

    header = (MOD / "screen_color_tables.h").read_text(encoding="utf-8")
    subprocess.run([sys.executable, str(MOD / "gen_tables.py"), "--check",
                    "--jackzhou-src", str(args.jackzhou_src)], check=True)

    # 1. Static model reference arrays intact.
    cave = hex_array(header, "k_sc_cave")
    expect_cave, _ = sc.assemble_cave(menu.encode_boot_config(None))
    assert cave == expect_cave
    ctx_static = context_table(header, "k_sc_context")
    assert ctx_static == [(sc.BASE + at, len(exp), exp) for at, exp in sc.CONTEXT]

    # 2. Relocated live engine + remote LUT override stub.
    menu.LIVE_CODE_VA = gt.LIVE_CODE_VA
    menu.LIVE_STATE_VA = gt.LIVE_STATE_VA
    cave_live, live_code_raw, live_meta = menu.assemble_live_cp(None)
    live_code = hex_array(header, "k_sc_live_code")
    ext_code = hex_array(header, "k_sc_ext_code")
    assert hex_array(header, "k_sc_cave_live") == cave_live
    assert len(live_code) == len(live_code_raw)

    # Decode branch at PATCH_OFF with capstone: must target EXT_VA.
    from capstone import Cs, CS_ARCH_ARM, CS_MODE_THUMB
    md = Cs(CS_ARCH_ARM, CS_MODE_THUMB)
    ins = list(md.disasm(live_code[gt.PATCH_OFF:gt.PATCH_OFF + 4],
                         gt.LIVE_CODE_VA + gt.PATCH_OFF))
    assert len(ins) == 1 and ins[0].mnemonic in ("b.w", "b") and int(ins[0].op_str.lstrip("#"), 16) == gt.EXT_VA

    # Non-table code outside the single 4-byte branch must equal jackZhou byte-for-byte.
    for i in range(gt.PATCH_OFF):
        assert live_code[i] == live_code_raw[i], f"engine byte changed at {i:#x}"
    for i in range(gt.PATCH_OFF + 4, live_meta["temp_table_va"] - gt.LIVE_CODE_VA):
        assert live_code[i] == live_code_raw[i], f"engine byte changed at {i:#x}"

    # Embedded temp table: hardware (R,G,B) byte order, warm = byte0 > byte2.
    tt_off = live_meta["temp_table_va"] - gt.LIVE_CODE_VA
    t0 = live_code[tt_off:tt_off + 4]
    t6 = live_code[tt_off + 24:tt_off + 28]
    assert t0[0] == 128 and t0[2] == 104 and t0[0] > t0[2]
    assert t6[0] == 116 and t6[2] == 128 and t6[2] > t6[0]

    # Remote stub: enable byte starts 0, and its branches return into the engine.
    enable_va = int(re.search(r"#define SC_EXT_ENABLE_VA\s+0x([0-9A-Fa-f]+)u", header).group(1), 16)
    lut_va = int(re.search(r"#define SC_EXT_LUT_VA\s+0x([0-9A-Fa-f]+)u", header).group(1), 16)
    ext_data_off = int(re.search(r"#define SC_EXT_DATA_OFF\s+(\d+)u", header).group(1))
    assert enable_va == gt.EXT_VA + ext_data_off and lut_va == enable_va + 4
    assert ext_code[ext_data_off:ext_data_off + 4] == bytes(4)  # enable = 0
    ext_ins = list(md.disasm(ext_code[:ext_data_off], gt.EXT_VA))
    targets = set()
    for x in ext_ins:
        if x.mnemonic.startswith("b") and x.op_str.startswith("#"):
            targets.add(int(x.op_str.lstrip("#"), 16))
    assert gt.GAM_LOOP_VA in targets and gt.MAT2_RESUME_VA in targets, [hex(t) for t in targets]

    # 3. Hooks & CP image cleanliness.
    live_hooks = hook_table(header, "k_sc_live_hooks")
    want_hooks = [(sc.BASE + off, orig, patched) for off, orig, patched in menu._live_cp_hooks()]
    assert len(live_hooks) == 7
    for (va, stock, patched, _), (wva, orig, changed) in zip(live_hooks, want_hooks):
        assert va == wva and stock == orig and patched == changed
        assert bl_target(va, stock) != bl_target(va, patched)

    live_ctx = context_table(header, "k_sc_live_context")
    assert live_ctx == [(sc.BASE + at, len(exp), exp) for at, exp in menu.CP_LIVE_CONTEXT]
    cp = args.cp.read_bytes()
    for va, size, exp in live_ctx + ctx_static:
        assert cp[va - sc.BASE:va - sc.BASE + size] == exp, f"context {va:#x}"
    for va, stock, *_ in live_hooks:
        assert cp[va - sc.BASE:va - sc.BASE + 4] == stock, f"stock BL {va:#x}"
    for base_va, n in ((sc.CAVE_VA, sc.CAVE_SIZE), (gt.LIVE_CODE_VA, len(live_code)),
                       (gt.EXT_VA, len(ext_code))):
        off = base_va - sc.BASE
        assert cp[off:off + n] == bytes(n), f"cave {base_va:#x} not zero in stock CP"
        assert 0x00128000 <= base_va and base_va + n <= 0x010C6B84, "outside UIPC code range"
        assert base_va + n <= gt.CAVE_LIMIT_END

    # 4. Safe preset + fine-adjustment model: never any Matrix2 non-through.
    _, prof_raw = menu.encode_lookup_tables(None)
    ident = [256 if r == c else 0 for r in range(3) for c in range(3)]
    safe_src = []
    for i in range(16):
        e = gt.swap_rb(prof_raw[i * 28:(i + 1) * 28])
        if (e[3] & 3) == 1:
            safe_src.append(i)
    assert len(safe_src) == 11 and f"#define SC_PROFILE_COUNT  11u" in header
    fine = blocks(header, "k_sc_fine_cfg")
    assert len(fine) == 495
    TINT, CON, MID = (-3.5, -1.5, 0.0, 1.5, 3.5), (-5.0, 0.0, 5.0), (1.0 / menu.GAMMA_STEP, 1.0, menu.GAMMA_STEP)
    for p, src_idx in enumerate(safe_src):
        row_raw = prof_raw[src_idx * 28:(src_idx + 1) * 28]
        vals = struct.unpack("<3BB3h9H", row_raw)
        boot = sc.normalize({"normalized": True, "in_camera_menu": True,
                             "rgb_gain_q7": vals[:3], "gamma_poly_q10": vals[4:7],
                             "matrix2_q8": sc.matrix_from_hw([sc._u10_to_s10(x) for x in vals[7:16]])})
        for t in range(5):
            for c in range(3):
                for g in range(3):
                    idx = ((((p * 5 + t) * 3 + c) * 3) + g)
                    cfg = fine[idx]
                    assert (cfg[3] & 3) == 1, (p, t, c, g, cfg[3])
                    assert all(32 <= x <= 240 for x in cfg[:3])
                    mu = [sc._u10_to_s10(x) for x in struct.unpack("<9H", cfg[10:28])]
                    assert list(sc.matrix_from_hw(mu)) == ident
                    if not menu.COLOR_PROFILES[src_idx].get("absolute") and (t, c, g) != (2, 1, 1):
                        norm = menu._preset_with(boot, {"tint_gm": TINT[t], "contrast": CON[c], "gamma_ratio": MID[g]})
                        want_raw = menu.encode_boot_config(norm)
                        assert cfg == gt.swap_rb(want_raw), (p, t, c, g)

    # 5. C module contract: ping-pong tags, no PCIDMA blind dirty writes.
    c = (MOD / "pilot_screen_color.c").read_text(encoding="utf-8")
    inc = (MOD / "pilot_screen_color_sigma.inc").read_text(encoding="utf-8")
    assert "g_pp_slot = (g_pp_slot + 1u) % SC_PP_SLOTS;" in c
    assert "g_pp_slot ^ 15u" in c
    assert "sc_cp_write(" not in c, "blind PCIDMA writes must not be used to poke dirty/request"
    assert "sc_trigger_display_refresh" not in c
    assert "pilot_ui_register_menu(" in c and "k_sc_langs" in c and "7u }," in (MOD / "localization.h").read_text()
    assert "sigma_ui_register_page(" in c and 'id          = "screen_color"' in inc
    for site in ("0x17B071Cu", "0x1C11EF4u", "0x34C6140u"):
        assert site not in header

    print("screen_color tables: PASS (v0.4.0 safe presets + ping-pong + LUT stub)")
    print(f"  {len(safe_src)} safe presets (excluded 5 Matrix2 non-through), {len(fine)} fine configs")
    print(f"  live engine {len(live_code)} B @ {gt.LIVE_CODE_VA:#x}, ext LUT stub {len(ext_code)} B @ {gt.EXT_VA:#x}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
