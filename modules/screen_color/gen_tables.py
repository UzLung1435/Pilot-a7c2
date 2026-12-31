#!/usr/bin/env python3
"""Generate screen_color_tables.h from the jackZhou a7c2-tools color model.

Hardware rules established by on-body A7C II 2.01 tests and capstone disassembly:

1. Gain byte order on this VPH is hardware (R,G,B): VPH_SET_RGBGAIN (0x00BE75B8)
   routes arg0 -> reg 0xF42A7328 bit[23:16], arg1 -> bit[15:8], arg2 -> bit[7:0],
   whereas jackZhou packs (B,G,R).  Compute in jackZhou's own model and apply
   swap_rb() once on every emitted config/table (byte0=R, byte2=B).

2. Matrix2 non-through mode (flags bit0 == 0, mat2_en=True) turns the LCD red
   on the real body.  Every preset that worked on-body (stock, green/magenta
   tint, firmware preset, brighter/darker midtones, contrast, red test) has
   flags bit0 == 1 and an identity Matrix2.  Therefore only presets with
   (flags & 3) == 1 and identity Matrix2 are exposed, and fine adjustments
   cover only tint (gain), contrast (tone poly) and midtones (tone poly).

3. Selection reaches the CP engine through its proven path: patch one of the
   16 prof_tbl slots via UIPC, then send a profile tag nibble selecting that
   slot which always differs from the previous nibble (ping-pong slots).  CP's
   ipc_handler then writes state + dirty on the CP CPU (no DMA writes to the
   state page or VPH request register; fine-control changes always trigger).

4. Future Spyder/ICC calibration (white point = RGB gain, per-channel TRC =
   the hardware's 3 x 49-point TRC LUT submitted by 0xBE770A) is prepared by a
   small LUT-override stub after the engine (inside the verified zero cave,
   all in CP code range so UIPC writes are CP-CPU coherent).  It ships with
   enable = 0, so the stock poly loop runs unchanged.

Usage:
    python3 gen_tables.py [--jackzhou-src ../.../src/looks] [--out screen_color_tables.h]
    python3 gen_tables.py --check
"""
from __future__ import annotations

import argparse
import hashlib
import importlib
import os
from pathlib import Path
import struct
import subprocess
import sys

HERE = Path(__file__).resolve().parent
WORKSPACE = HERE.parents[2]
DEFAULT_SRC = WORKSPACE / "jackZhou-a7c2-tools" / "src" / "looks"
DEFAULT_OUT = HERE / "screen_color_tables.h"

SC_SO = "pilot_screen_color.so"

LIVE_CODE_VA = 0xC2F500
LIVE_STATE_VA = 0x01268AE0
CAVE_LIMIT_END = 0xC30058          # verified zero run 0xC2F490..0xC30058
GAM_LOOP_VA = 0xC2F670             # movs r5, #0x93 (poly loop start)
MAT2_RESUME_VA = 0xC2F6AE          # adds r6, #0xa (Matrix2 copy after gamma)
PATCH_OFF = 0x16C                  # live_code offset of subw r4, r0, #0x128
PATCH_ORIG_BYTES = bytes.fromhex("a0f22814")  # u32w(0xF2A0, 0x1428) little-endian
EXT_VA = 0xC2F920


def load_model(src: Path):
    src = src.resolve()
    if not (src / "looktool" / "screencolor.py").is_file():
        raise SystemExit(f"jackZhou looktool not found under {src}")
    sys.path.insert(0, str(src))
    sc = importlib.import_module("looktool.screencolor")
    menu = importlib.import_module("looktool.screencolormenu")
    assert sc.BASE == 0x108000, hex(sc.BASE)
    assert sc.CAVE_VA == 0xC2F3E0 and sc.CAVE_SIZE == 176
    assert sc.CFG_VA == 0xC2F474 and sc.CFG_SIZE == 28
    assert len(sc.HOOK_SPECS) == 5 and len(sc.CONTEXT) == 11
    assert len(menu.TEMP_STEPS) == 7 and len(menu.COLOR_PROFILES) == 16
    return sc, menu


def git_head(src: Path) -> str:
    try:
        return subprocess.check_output(
            ["git", "-C", str(src.parents[1]), "rev-parse", "--short", "HEAD"],
            text=True, stderr=subprocess.DEVNULL).strip()
    except Exception:
        return "unknown"


def c_bytes(data: bytes, per_line: int = 16) -> str:
    return ",\n        ".join(
        ", ".join(f"0x{b:02X}u" for b in data[i:i + per_line])
        for i in range(0, len(data), per_line))


def c_str(value: str) -> str:
    return '"' + value.replace("\\", "\\\\").replace('"', '\\"') + '"'


def swap_rb(cfg: bytes) -> bytes:
    """jackZhou (B,G,R) gain bytes -> hardware (R,G,B) gain bytes."""
    return bytes((cfg[2], cfg[1], cfg[0])) + bytes(cfg[3:])


def assemble_ext(ext_va: int, gam_loop_va: int, resume_va: int):
    """Build the remote gamma-LUT override stub with keystone (Thumb-2)."""
    import keystone
    ks = keystone.Ks(keystone.KS_ARCH_ARM, keystone.KS_MODE_THUMB)

    def emit(enable_va: int, lut_va: int) -> bytes:
        asm = f"""
            sub.w r4, r0, #0x128
            movw r3, #{enable_va & 0xFFFF}
            movt r3, #{enable_va >> 16}
            ldrb r3, [r3]
            cmp r3, #0
            bne copy_lut
            b.w {gam_loop_va}
        copy_lut:
            movs r5, #147
            movw r2, #{lut_va & 0xFFFF}
            movt r2, #{lut_va >> 16}
        copy_loop:
            ldrh r1, [r2]
            strh r1, [r4]
            adds r2, #2
            adds r4, #2
            subs r5, #1
            bne copy_loop
            b.w {resume_va}
        """
        enc, _ = ks.asm(asm, ext_va)
        return bytes(enc)

    enable_va = lut_va = 0
    for _ in range(5):
        raw = emit(enable_va or 0, lut_va or 0)
        align = (4 - (len(raw) & 3)) & 3
        new_enable = ext_va + len(raw) + align
        new_lut = new_enable + 4
        if (new_enable, new_lut) == (enable_va, lut_va):
            break
        enable_va, lut_va = new_enable, new_lut
    raw = emit(enable_va, lut_va)
    align = (4 - (len(raw) & 3)) & 3
    assert ext_va + len(raw) + align == enable_va, "stub layout did not converge"
    header = bytes(4)  # enable=0, reserved, seq16
    lut49 = b"".join(struct.pack("<H", round(i * 1023 / 48)) for i in range(49))
    lut_full = lut49 * 3  # 3 channels x 49 points, neutral initial content
    assert len(lut_full) == 294
    blob = raw + b"\x00" * align + header + lut_full
    return blob, len(raw) + align, enable_va, lut_va


def build(sc, menu, src: Path) -> str:
    cave_prefix, hook_windows = sc._hook_targets()
    boot_cfg = menu.encode_boot_config(None)
    cave, meta = sc.assemble_cave(boot_cfg)

    hooks = [(sc.BASE + off, orig, changed, kind)
             for off, orig, changed, kind in hook_windows]
    ctx = [(sc.BASE + at, exp) for at, exp in sc.CONTEXT]

    # Relocated CP live engine.
    menu.LIVE_CODE_VA = LIVE_CODE_VA
    menu.LIVE_STATE_VA = LIVE_STATE_VA
    cave_live, live_code_raw, live_meta = menu.assemble_live_cp(None)
    tt_off = live_meta["temp_table_va"] - LIVE_CODE_VA
    pt_off = live_meta["profile_table_va"] - LIVE_CODE_VA
    assert tt_off + 28 == pt_off
    assert EXT_VA >= LIVE_CODE_VA + pt_off + 16 * 28, "ext must follow engine + tables"

    # Fix gain byte order in embedded tables.
    tb = bytearray()
    for i in range(7):
        e = bytearray(live_code_raw[tt_off + 4 * i:tt_off + 4 * i + 4])
        tb.extend(bytes((e[2], e[1], e[0], e[3])))
    prof_fixed = b"".join(swap_rb(live_code_raw[pt_off + 28 * i:pt_off + 28 * (i + 1)])
                          for i in range(16))
    live_with_fixed_tables = (live_code_raw[:tt_off] + bytes(tb) + prof_fixed +
                              live_code_raw[pt_off + 16 * 28:])

    ext_blob, ext_data_off, enable_va, lut_va = assemble_ext(EXT_VA, GAM_LOOP_VA, MAT2_RESUME_VA)
    assert EXT_VA + len(ext_blob) <= CAVE_LIMIT_END, "ext overflows verified zero cave"

    import keystone
    ks = keystone.Ks(keystone.KS_ARCH_ARM, keystone.KS_MODE_THUMB)
    branch, _ = ks.asm(f"b.w {EXT_VA}", LIVE_CODE_VA + PATCH_OFF)
    branch = bytes(branch)
    assert len(branch) == 4
    assert live_with_fixed_tables[PATCH_OFF:PATCH_OFF + 4] == PATCH_ORIG_BYTES
    live_code = (live_with_fixed_tables[:PATCH_OFF] + branch +
                 live_with_fixed_tables[PATCH_OFF + 4:])

    live_hooks = [(sc.BASE + off, orig, patched) for off, orig, patched in menu._live_cp_hooks()]
    live_ctx = [(sc.BASE + at, exp) for at, exp in menu.CP_LIVE_CONTEXT]

    # Safe presets: only (flags & 3) == 1 (through mode) with identity Matrix2.
    _, prof_raw = menu.encode_lookup_tables(None)
    safe_src = []
    ident = [256 if r == c else 0 for r in range(3) for c in range(3)]
    for i in range(16):
        entry = swap_rb(prof_raw[i * 28:(i + 1) * 28])
        if (entry[3] & 0x03) == 0x01:
            vals = struct.unpack('<3BB3h9H', entry)
            logical = sc.matrix_from_hw([sc._u10_to_s10(x) for x in vals[7:16]])
            assert list(logical) == ident, f"non-identity matrix in safe preset {i}"
            safe_src.append(i)
    assert len(safe_src) == 11, safe_src
    prof_en = [menu.COLOR_PROFILES[i]["name_en"] for i in safe_src]
    prof_zh = [menu.COLOR_PROFILES[i]["name_zh"] for i in safe_src]
    prof_default = safe_src.index(7)  # "Firmware Preset"
    temp_en = [r["label_en"] for r in menu.TEMP_STEPS]
    temp_zh = [r["label_zh"] for r in menu.TEMP_STEPS]

    TINT = (-3.5, -1.5, 0.0, 1.5, 3.5)                     # G+2, G+1, 0, M+1, M+2
    CON = (-5.0, 0.0, 5.0)                                # -1, 0, +1
    MID = (1.0 / menu.GAMMA_STEP, 1.0, menu.GAMMA_STEP)    # darker, standard, brighter
    fine = []
    for p, src_idx in enumerate(safe_src):
        row_raw = prof_raw[src_idx * 28:(src_idx + 1) * 28]
        vals = struct.unpack('<3BB3h9H', row_raw)
        boot = sc.normalize({'normalized': True, 'in_camera_menu': True,
                             'rgb_gain_q7': vals[:3], 'gamma_poly_q10': vals[4:7],
                             'matrix2_q8': sc.matrix_from_hw(
                                 [sc._u10_to_s10(x) for x in vals[7:16]])})
        is_absolute = bool(menu.COLOR_PROFILES[src_idx].get('absolute'))
        for t in range(5):
            for c in range(3):
                for g in range(3):
                    if is_absolute or (t, c, g) == (2, 1, 1):
                        cfg_raw = row_raw
                    else:
                        norm = menu._preset_with(boot, {
                            'tint_gm': TINT[t], 'contrast': CON[c], 'gamma_ratio': MID[g]})
                        cfg_raw = menu.encode_boot_config(norm) if norm else menu.encode_boot_config(None)
                    cfg = swap_rb(cfg_raw)
                    assert (cfg[3] & 0x03) == 0x01, (p, t, c, g, hex(cfg[3]))
                    fine.append(cfg)
    FINE_COUNT = len(safe_src) * 5 * 3 * 3
    assert FINE_COUNT == 495

    fine_labels = {
        'TINT': (("G+2", "G+1", "0", "M+1", "M+2"),
                 ("偏绿 G+2", "偏绿 G+1", "标准", "偏品 M+1", "偏品 M+2")),
        'CONTRAST': (("Contrast -1", "Standard", "Contrast +1"),
                     ("对比度 -1", "标准", "对比度 +1")),
        'MID': (("Darker Midtones", "Standard", "Brighter Midtones"),
                ("压暗中间调", "标准", "提亮中间调")),
    }

    digest = hashlib.sha256(cave_live + live_code + ext_blob +
                            b"".join(fine)).hexdigest()
    out = []
    a = out.append
    a("/* Generated by modules/screen_color/gen_tables.py -- DO NOT EDIT BY HAND.")
    a(f" * Source: jackZhou a7c2-tools src/looks @ {git_head(src)}")
    a(f" * Colour model: screencolor.py + screencolormenu.py; sha256={digest}")
    a(" * Gain byte order = hardware (R,G,B); only through-mode identity-Matrix2")
    a(" * presets/fine configs are emitted (Matrix2 non-through red-screen avoided).")
    a(" */")
    a("#ifndef PILOT_SCREEN_COLOR_TABLES_H")
    a("#define PILOT_SCREEN_COLOR_TABLES_H")
    a("")
    a("#include <stdint.h>")
    a("#include <stddef.h>")
    a("")
    a(f'#define SC_MODULE_SO "{SC_SO}"')
    a(f"#define SC_CP_BASE        0x{sc.BASE:08X}u")
    a(f"#define SC_CAVE_VA        0x{sc.CAVE_VA:08X}u")
    a("#define SC_CAVE_SIZE      176u")
    a(f"#define SC_CFG_VA         0x{sc.CFG_VA:08X}u")
    a(f"#define SC_CFG_SIZE       {sc.CFG_SIZE}u")
    a("#define SC_TEMP_COUNT     7u")
    a(f"#define SC_PROFILE_COUNT  {len(safe_src)}u")
    a("#define SC_HOOK_COUNT     5u")
    a("#define SC_CONTEXT_COUNT  11u")
    a("/* Neutral defaults: raw temperature 4 (Standard), 'Firmware Preset'. */")
    a("#define SC_TEMP_DEFAULT   4")
    a(f"#define SC_PROFILE_DEFAULT {prof_default}")
    a("")
    a(f"#define SC_VPH_SLOT_CH_TABLE_VA 0x{sc.VPH_SLOT_CH_TABLE_VA:08X}u")
    a(f"#define SC_VPH_SLOT0_ACTIVE_VA  0x{menu.VPH_SLOT0_ACTIVE_VA:08X}u")
    a(f"#define SC_VPH_SLOT0_DIRTY_VA   0x{menu.VPH_SLOT0_DIRTY_VA:08X}u")
    a(f"#define SC_LIVE_STATE_VA        0x{LIVE_STATE_VA:08X}u")
    a("#define SC_LIVE_STATE_BYTES     0x40u")
    a(f"#define SC_LIVE_CODE_VA         0x{LIVE_CODE_VA:08X}u")
    a(f"#define SC_LIVE_CODE_SIZE       {len(live_code)}u")
    a(f"#define SC_LIVE_HOOK_COUNT      {len(live_hooks)}u")
    a(f"#define SC_LIVE_CONTEXT_COUNT   {len(live_ctx)}u")
    a(f"#define SC_PROFILE_TABLE_VA     0x{live_meta['profile_table_va']:08X}u")
    a(f"#define SC_PROFILE_TABLE_OFF    {pt_off}u")
    a("#define SC_PP_SLOTS             16u /* prof_tbl slots used as ping-pong pool */")
    a("")
    a("/* Remote 3x49-point TRC LUT override stub (for ICC/Spyder calibration).")
    a(" * enable=0 at boot/install -> stock poly gamma path unchanged. */")
    a(f"#define SC_EXT_VA               0x{EXT_VA:08X}u")
    a(f"#define SC_EXT_SIZE             {len(ext_blob)}u")
    a(f"#define SC_EXT_DATA_OFF         {ext_data_off}u /* code part length */")
    a(f"#define SC_EXT_ENABLE_VA        0x{enable_va:08X}u")
    a(f"#define SC_EXT_LUT_VA           0x{lut_va:08X}u")
    a("#define SC_EXT_LUT_WORDS        147u")
    a("")
    a("#define SC_TINT_COUNT          5u")
    a("#define SC_CONTRAST_COUNT      3u")
    a("#define SC_MID_COUNT           3u")
    a(f"#define SC_FINE_CFG_COUNT      {FINE_COUNT}u")
    a("#define SC_FINE_INDEX(p,t,c,g) ((((size_t)(p)*5u + (size_t)(t))*3u + (size_t)(c))*3u + (size_t)(g))")
    a(f"#define SC_AP_BB_SEND_OFF       0x{menu.AP_BB_SEND_FN:08X}u")
    a("static const uint8_t k_sc_ap_bb_send_prologue[16] = {")
    bb_prologue = bytes.fromhex('fd7bb8a9fd030091f55b02a9b6c30191')
    a("    " + ", ".join(f"0x{b:02X}u" for b in bb_prologue) + " };")
    a("")
    a("typedef struct { uint32_t va; uint8_t size; uint8_t bytes[20]; } ScCheck;")
    a("typedef struct { uint32_t va; uint8_t stock[4]; uint8_t patched[4]; const char *kind; } ScHook;")
    a("")
    a("__attribute__((unused)) static const uint8_t k_sc_cave[SC_CAVE_SIZE] = {")
    a("        " + c_bytes(cave) + " };")
    a("")
    a("__attribute__((unused)) static const ScCheck k_sc_context[SC_CONTEXT_COUNT] = {")
    for va, exp in ctx:
        a(f"    {{ 0x{va:08X}u, {len(exp)}u, {{{', '.join(f'0x{b:02X}u' for b in exp)}}} }},")
    a("};")
    a("")
    a("__attribute__((unused)) static const ScHook k_sc_hooks[SC_HOOK_COUNT] = {")
    for va, orig, changed, kind in hooks:
        o = ", ".join(f"0x{b:02X}u" for b in orig)
        c = ", ".join(f"0x{b:02X}u" for b in changed)
        a(f'    {{ 0x{va:08X}u, {{{o}}}, {{{c}}}, "{kind}" }},')
    a("};")
    a("")
    a("/* Runtime CP live engine with the 4-byte b.w branch into the LUT stub. */")
    a("static const uint8_t k_sc_live_code[SC_LIVE_CODE_SIZE] = {")
    a("        " + c_bytes(live_code) + " };")
    a("")
    a("/* Remote LUT override code + 4B control header (enable=0) + 3x49 LUT. */")
    a("static const uint8_t k_sc_ext_code[SC_EXT_SIZE] = {")
    a("        " + c_bytes(ext_blob) + " };")
    a("")
    a("static const uint8_t k_sc_cave_live[SC_CAVE_SIZE] = {")
    a("        " + c_bytes(cave_live) + " };")
    a("")
    a("static const ScHook k_sc_live_hooks[SC_LIVE_HOOK_COUNT] = {")
    for va, orig, patched in live_hooks:
        o = ", ".join(f"0x{b:02X}u" for b in orig)
        c = ", ".join(f"0x{b:02X}u" for b in patched)
        a(f'    {{ 0x{va:08X}u, {{{o}}}, {{{c}}}, "live" }},')
    a("};")
    a("")
    a("static const ScCheck k_sc_live_context[SC_LIVE_CONTEXT_COUNT] = {")
    for va, exp in live_ctx:
        a(f"    {{ 0x{va:08X}u, {len(exp)}u, {{{', '.join(f'0x{b:02X}u' for b in exp)}}} }},")
    a("};")
    a("")
    for name, values in (("SC_TEMP_LABELS_EN", temp_en), ("SC_TEMP_LABELS_ZH", temp_zh),
                         ("SC_PROFILE_LABELS_EN", prof_en), ("SC_PROFILE_LABELS_ZH", prof_zh)):
        a(f"static const char *const {name}[{len(values)}] = {{")
        a("    " + ", ".join(c_str(v) for v in values) + ",")
        a("};")
        a("")
    a("/* [profile 0..10][tint 0..4][contrast 0..2][mid 0..2] -> 28B config. */")
    a("static const uint8_t k_sc_fine_cfg[SC_FINE_CFG_COUNT][SC_CFG_SIZE] = {")
    for i, cfg in enumerate(fine):
        a("    { " + c_bytes(cfg, 28) + " },")
    a("};")
    a("")
    for name, (en, zh) in fine_labels.items():
        for lang, values in (("EN", en), ("ZH", zh)):
            a(f"static const char *const SC_{name}_LABELS_{lang}[{len(values)}] = {{")
            a("    " + ", ".join(c_str(v) for v in values) + ",")
            a("};")
    a("")
    a("#endif /* PILOT_SCREEN_COLOR_TABLES_H */")
    return "\n".join(out) + "\n"


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--jackzhou-src", type=Path,
                   default=Path(os.environ.get("JACKZHOU_SRC", DEFAULT_SRC)))
    p.add_argument("--out", type=Path, default=DEFAULT_OUT)
    p.add_argument("--check", action="store_true")
    args = p.parse_args()
    sc, menu = load_model(args.jackzhou_src)
    text = build(sc, menu, args.jackzhou_src)
    if args.check:
        cur = args.out.read_text(encoding="utf-8") if args.out.exists() else ""
        if cur != text:
            raise SystemExit("screen_color_tables.h is stale; run gen_tables.py")
        print("screen_color_tables.h OK")
        return
    args.out.write_text(text, encoding="utf-8", newline="\n")
    print(f"wrote {args.out} ({len(text)} bytes)")


if __name__ == "__main__":
    main()
