#!/usr/bin/env python3
"""Build the A7 C II still-LUT CP stubs (TZ, CC route, LV) and emit a7c2_cp_stub.h.

Run inside WSL:
  python3 /mnt/d/Code/Sony_Cam_Compare/Pilot/modules/pplut_still_a7c2/gen_cp_stub.py
"""
import struct
import subprocess
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
CP_BIN = Path("/mnt/d/Code/Sony_Cam_Compare/work/a7c2_cp_orig.bin")
CP_BASE = 0x108000
CAVE_START = 0xC644A0
CAVE_END = 0xC65F24

TZ_HOOKS = [
    ("tz_xfer_hook", 0x481080, True),
    ("tz_rel0_hook", 0x4814A4, True),
    ("tz_rel1_hook", 0x4814AC, True),
]

LV_HOOK_SPECS = [
    ("START",   "lv_start_dst_hook",  0x004D0F52, True),
    ("END",     "lv_rc_end_hook",     0x004D0BA4, False),
    ("GUARD0",  "lv_vfx_acq_guard",   0x0054D088, True),
    ("GUARD1",  "lv_vfx_acq_guard",   0x0054D57E, True),
    ("GUARD2",  "lv_vfx_acq_guard",   0x0054D6A0, True),
    ("GUARD3",  "lv_vfx_acq_guard",   0x00BB2AA4, True),
    ("GUARD4",  "lv_vfx_acq_guard",   0x00BB2B4E, True),
    ("VDF",     "lv_vdf_update_hook", 0x001F9CC8, True),
    ("POOLSEL", "lv_pool_sel_hook",   0x00B1F5A6, False),
]

CC_ENTRY_VA = 0x0023FBF8
CC_TARGET_VA = 0x0023FEAC
CC_REJECT_VA = 0x0023FF4C
GAM_PROBE_VA = 0x0042B220

CC = "/usr/bin/arm-linux-gnueabi-gcc"
LD = "/usr/bin/arm-linux-gnueabi-ld"
OBJCOPY = "/usr/bin/arm-linux-gnueabi-objcopy"
NM = "/usr/bin/arm-linux-gnueabi-nm"
SIZE = "/usr/bin/arm-linux-gnueabi-size"


def read_cp(va, n):
    with CP_BIN.open("rb") as f:
        f.seek(va - CP_BASE)
        d = f.read(n)
    assert len(d) == n, f"short CP read at {va:#x}"
    return d


def enc_branch(src, dst, link=True):
    """Encode 32-bit Thumb-2 BL (link=True) or B.W (link=False)."""
    off = dst - (src + 4)
    assert -(1 << 24) <= off < (1 << 24) and off % 2 == 0, (
        f"branch out of range: {src:#x} -> {dst:#x} ({off})"
    )
    S = (off >> 24) & 1
    I1, I2 = (off >> 23) & 1, (off >> 22) & 1
    J1, J2 = 1 - (I1 ^ S), 1 - (I2 ^ S)
    h1 = 0xF000 | (S << 10) | ((off >> 12) & 0x3FF)
    h2 = (0xD000 if link else 0x9000) | (J1 << 13) | (J2 << 11) | ((off >> 1) & 0x7FF)
    return struct.pack("<HH", h1, h2)


def cbytes(data, indent=4):
    return "\n".join(
        " " * indent + ", ".join(f"0x{b:02X}u" for b in data[i:i + 16]) + ","
        for i in range(0, len(data), 16)
    )


def compile_stub(src_name, base_va, td):
    stem = Path(src_name).stem
    lds = td / f"{stem}.ld"
    lds.write_text(
        f"SECTIONS {{\n"
        f"  . = {base_va:#x};\n"
        f"  .text : {{ *(.text.entry) *(.text*) *(.rodata*) }}\n"
        f"  .bss  : {{ *(.bss*) *(COMMON) }}\n"
        f"  /DISCARD/ : {{ *(.ARM.*) *(.comment) *(.note*) }}\n"
        f"}}\n"
    )
    obj, elf, binf = (td / f"{stem}.o", td / f"{stem}.elf", td / f"{stem}.bin")
    subprocess.run([CC, "-mthumb", "-mcpu=cortex-a7", "-mfloat-abi=soft", "-Os",
                    "-fno-builtin", "-fno-stack-protector", "-ffreestanding",
                    "-nostdlib", "-fno-jump-tables",
                    "-fno-tree-loop-distribute-patterns", "-Wall", "-Wextra", "-Werror",
                    "-c", str(HERE / src_name), "-o", str(obj)], check=True)
    undef = subprocess.check_output([NM, "-u", str(obj)], text=True).strip()
    assert not undef, f"undefined symbols in {src_name}:\n{undef}"
    subprocess.run([LD, "-T", str(lds), "-o", str(elf), str(obj)], check=True)
    for line in subprocess.check_output([SIZE, "-A", str(elf)], text=True).splitlines():
        p = line.split()
        if len(p) >= 2 and p[0] in (".data", ".bss"):
            assert int(p[1]) == 0, f"nonzero {p[0]} in {src_name}: {line}"
    subprocess.run([OBJCOPY, "-O", "binary", "-j", ".text", str(elf), str(binf)], check=True)
    blob = binf.read_bytes()
    while len(blob) % 4 != 0:
        blob += b"\x00\xbf"
    syms = {}
    for line in subprocess.check_output([NM, "--defined-only", str(elf)], text=True).splitlines():
        p = line.split()
        if len(p) >= 3:
            syms[p[2]] = int(p[0], 16) & ~1
    return blob, syms


def build_cc_route(cc_route_va):
    stock = read_cp(CC_ENTRY_VA, 40)
    assert stock[:4] == b"\x00\xf0\xa8\x81", f"unexpected CC_ENTRY stock: {stock[:8].hex()}"
    resume = CC_ENTRY_VA + len(stock)
    reject_tramp = cc_route_va + len(stock) + 4
    code = bytearray(stock)
    for off, cond in ((0, 0), (16, 5), (26, 0), (36, 1)):
        disp = reject_tramp - (cc_route_va + off + 4)
        assert 0 <= disp <= 254 and disp % 2 == 0, f"disp={disp}"
        code[off:off + 4] = struct.pack("<HH", 0xD000 | (cond << 8) | (disp // 2), 0xBF00)
    code += enc_branch(cc_route_va + len(code), resume, False)
    assert cc_route_va + len(code) == reject_tramp
    # Original r4 was already saved at [sp, #0] at 0x0023F8B4 before r4=0x01793BB0;
    # jump to 0x0023FEAC so ldr.w r1, [r0, #0x180] and ldr r4, [sp] both run.
    code += enc_branch(cc_route_va + len(code), CC_TARGET_VA, False)
    return bytes(code), stock[:4], enc_branch(CC_ENTRY_VA, cc_route_va, False)


def main():
    cp_all = CP_BIN.read_bytes()
    with tempfile.TemporaryDirectory() as td_str:
        td = Path(td_str)

        tz_base = CAVE_START
        tz_blob, tz_syms = compile_stub("cp_tanzaku_stub_a7c2.c", tz_base, td)
        assert tz_syms["tz_xfer_hook"] == tz_base, tz_syms
        assert "tz_rel0_hook" in tz_syms and "tz_rel1_hook" in tz_syms, tz_syms

        cc_base = (tz_base + len(tz_blob) + 15) & ~3
        cc_blob, cc_entry_stock, cc_entry_patch = build_cc_route(cc_base)
        cc_route_stock = read_cp(cc_base, len(cc_blob))
        gam_stock = read_cp(GAM_PROBE_VA, 2)
        assert gam_stock == b"\x30\xb1", f"unexpected GAM stock: {gam_stock.hex()}"
        gam_patch = b"\x00\xbf"

        lv_base = (cc_base + len(cc_blob) + 15) & ~3
        lv_blob, lv_syms = compile_stub("cp_lv_stub_a7c2.c", lv_base, td)
        assert lv_syms["lv_start_dst_hook"] == lv_base, lv_syms
        assert lv_base + len(lv_blob) <= CAVE_END, (
            f"cave overflow: {lv_base + len(lv_blob):#x} > {CAVE_END:#x}"
        )

    tz_stock_blob = read_cp(tz_base, len(tz_blob))
    lv_stock_blob = read_cp(lv_base, len(lv_blob))
    ctrl_stock = read_cp(0xC64480, 24)
    assert all(b == 0 for b in ctrl_stock), "ctrl area not zero"
    assert all(b == 0 for b in cc_route_stock), "cc cave not zero"
    assert all(b == 0 for b in tz_stock_blob), "tz cave not zero"
    assert all(b == 0 for b in lv_stock_blob), "lv cave not zero"

    tz_hooks = []
    for sym, va, link in TZ_HOOKS:
        stk = read_cp(va, 4)
        assert cp_all.count(stk) >= 1
        tz_hooks.append((va, stk, enc_branch(va, tz_syms[sym], link)))

    lv_hooks = []
    for name, sym, va, link in LV_HOOK_SPECS:
        stk = read_cp(va, 4)
        lv_hooks.append((name, va, stk, enc_branch(va, lv_syms[sym], link)))

    hdr = f"""/* Generated: A7 C II FW2.01 still-LUT CP stubs (do not edit by hand). */
#ifndef A7C2_CP_STUB_H
#define A7C2_CP_STUB_H
#include <stdint.h>

#define A7C2_TZ_STUB_VA      {tz_base:#010x}ULL
#define A7C2_TZ_STUB_LEN     {len(tz_blob)}u
#define A7C2_TZ_STATE_WORDS  29u
#define A7C2_TZ_CTRL_VA      0x00C64480ULL
#define A7C2_TZ_MODE_VA      0x00C64480ULL
#define A7C2_TZ_ENABLE_VA    0x00C64484ULL
#define A7C2_TZ_STATE_PTR_VA 0x00C64488ULL
#define A7C2_TZ_HOOK_COUNT   3u
#define A7C2_TZ_MAGIC        0x545A4D4Cu

#define A7C2_CC_ROUTE_VA     {cc_base:#010x}ULL
#define A7C2_CC_ROUTE_LEN    {len(cc_blob)}u
#define A7C2_CC_ENTRY_VA     {CC_ENTRY_VA:#010x}ULL
#define A7C2_GAM_PROBE_VA    {GAM_PROBE_VA:#010x}ULL

#define A7C2_LV_STUB_VA      {lv_base:#010x}ULL
#define A7C2_LV_STUB_LEN     {len(lv_blob)}u
#define A7C2_LV_STATE_OFF    0x100u
#define A7C2_LV_STATE_WORDS  53u
#define A7C2_LV_TOTAL_BYTES  0x600u
#define A7C2_LV_MODE_VA      0x00C6448CULL
#define A7C2_LV_LUTGEN_VA    0x00C64490ULL
#define A7C2_LV_STATE_PTR_VA 0x00C64494ULL
#define A7C2_LV_HOOK_COUNT   {len(lv_hooks)}u
#define A7C2_LV_MAGIC        0x4C564D4Cu

static const uint64_t kA7C2TzHookVa[A7C2_TZ_HOOK_COUNT] = {{
{chr(10).join(f'    {va:#010x}ULL,' for va, _, _ in tz_hooks)}
}};
static const uint8_t kA7C2TzHookStock[A7C2_TZ_HOOK_COUNT][4] = {{
{chr(10).join('    { ' + ', '.join(f'0x{b:02X}u' for b in stk) + ' },' for _, stk, _ in tz_hooks)}
}};
static const uint8_t kA7C2TzHookPatch[A7C2_TZ_HOOK_COUNT][4] = {{
{chr(10).join('    { ' + ', '.join(f'0x{b:02X}u' for b in pat) + ' },' for _, _, pat in tz_hooks)}
}};
static const uint8_t kA7C2TzCaveStock[A7C2_TZ_STUB_LEN] = {{
{cbytes(tz_stock_blob)}
}};
static const uint8_t kA7C2TzCavePatch[A7C2_TZ_STUB_LEN] = {{
{cbytes(tz_blob)}
}};
static const uint8_t kA7C2TzCtrlStock[24] = {{
{cbytes(ctrl_stock, 4)}
}};

static const uint8_t kA7C2CcRouteStock[A7C2_CC_ROUTE_LEN] = {{
{cbytes(cc_route_stock)}
}};
static const uint8_t kA7C2CcRoutePatch[A7C2_CC_ROUTE_LEN] = {{
{cbytes(cc_blob)}
}};
static const uint8_t kA7C2CcEntryStock[4] = {{
    {', '.join(f'0x{b:02X}u' for b in cc_entry_stock)}
}};
static const uint8_t kA7C2CcEntryPatch[4] = {{
    {', '.join(f'0x{b:02X}u' for b in cc_entry_patch)}
}};
static const uint8_t kA7C2GamStock[2] = {{ 0x30u, 0xB1u }};
static const uint8_t kA7C2GamPatch[2] = {{ 0x00u, 0xBFu }};

static const uint64_t kA7C2LvHookVa[A7C2_LV_HOOK_COUNT] = {{
{chr(10).join(f'    {va:#010x}ULL, /* {name} */' for name, va, _, _ in lv_hooks)}
}};
static const uint8_t kA7C2LvHookStock[A7C2_LV_HOOK_COUNT][4] = {{
{chr(10).join('    { ' + ', '.join(f'0x{b:02X}u' for b in stk) + f' }}, /* {name} */' for name, _, stk, _ in lv_hooks)}
}};
static const uint8_t kA7C2LvHookPatch[A7C2_LV_HOOK_COUNT][4] = {{
{chr(10).join('    { ' + ', '.join(f'0x{b:02X}u' for b in pat) + f' }}, /* {name} */' for name, _, _, pat in lv_hooks)}
}};
static const uint8_t kA7C2LvCaveStock[A7C2_LV_STUB_LEN] = {{
{cbytes(lv_stock_blob)}
}};
static const uint8_t kA7C2LvCavePatch[A7C2_LV_STUB_LEN] = {{
{cbytes(lv_blob)}
}};

/* MLUT_SetHV crop fix: post-crop fp+0x30/0x34 instead of +0x20/0x24. */
#define A7C2_MLUT_HV0_VA     0x00BB3A3CULL
#define A7C2_MLUT_HV1_VA     0x00BB3A42ULL

#endif
"""
    (HERE / "a7c2_cp_stub.h").write_text(hdr)
    total_used = (lv_base + len(lv_blob)) - CAVE_START
    print(f"tz: {len(tz_blob)}B @ {tz_base:#x}, cc: {len(cc_blob)}B @ {cc_base:#x}, lv: {len(lv_blob)}B @ {lv_base:#x}")
    print(f"total cave used: {total_used}/{CAVE_END - CAVE_START} bytes")
    print("tz syms:", {k: hex(v) for k, v in tz_syms.items() if k.startswith("tz_")})
    print("lv syms:", {k: hex(v) for k, v in lv_syms.items() if k.startswith("lv_")})
    for va, stk, pat in tz_hooks:
        print(f"tz hook 0x{va:x}: {stk.hex()} -> {pat.hex()}")
    for name, va, stk, pat in lv_hooks:
        print(f"lv hook {name:7s} 0x{va:x}: {stk.hex()} -> {pat.hex()}")
    print("cc hook:", f"0x{CC_ENTRY_VA:x}: {cc_entry_stock.hex()} -> {cc_entry_patch.hex()}")


if __name__ == "__main__":
    main()
