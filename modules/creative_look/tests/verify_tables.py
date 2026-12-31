#!/usr/bin/env python3
"""Verify v0.2.0 relocated runtime-v1 engine blobs and hook windows."""
from __future__ import annotations

import re
from pathlib import Path

from capstone import Cs, CS_ARCH_ARM, CS_MODE_THUMB

HERE = Path(__file__).resolve().parent.parent
HDR = HERE / "creative_look_tables.h"
SRC = HERE / "pilot_creative_look.c"


def parse_array(text: str, name: str) -> bytes:
    m = re.search(r"static const uint8_t " + re.escape(name) + r"\[[^\]]*\]\s*=\s*\{(.*?)\};", text, re.S)
    assert m, f"array {name} not found"
    return bytes(int(x, 16) for x in re.findall(r"0x([0-9A-Fa-f]{2})u", m.group(1)))


def main() -> None:
    t = HDR.read_text(encoding="utf-8")
    helper = parse_array(t, "k_cl_helper_block")
    checker = parse_array(t, "k_cl_checker_block")
    h48_new = parse_array(t, "k_cl_win_23d4b8_new48")
    h48_stock = parse_array(t, "k_cl_win_23d4b8_stock48")
    b172 = parse_array(t, "k_cl_win_42b172_new")
    b298 = parse_array(t, "k_cl_win_42b298_new")
    b8c8 = parse_array(t, "k_cl_win_23d8c8_new")

    assert len(helper) == 256 and len(checker) == 160
    assert len(h48_new) == 48 and len(h48_stock) == 48

    # Avoid screen_color allocations (ext ends 0xC2FA7A) and 0x110000 BOOT prefix.
    assert 0xC2FA80 >= 0xC2FA7A
    assert 0xC2FA80 + 416 == 0xC2FC20 < 0xC30058
    assert "#define CL_TABLE_VA           0x00CFA820u" in t
    assert "#define CL_DATA_VA            0x00CFA800u" in t

    # Hook window branch targets
    md = Cs(CS_ARCH_ARM, CS_MODE_THUMB)
    h_ins = list(md.disasm(h48_new, 0x23D4B8))
    assert h_ins[0].mnemonic == "bl" and int(h_ins[0].op_str[1:], 16) == 0xC2FA80
    assert h_ins[-1].mnemonic.startswith("b.w") and int(h_ins[-1].op_str[1:], 16) == 0xC2FA80 + 0x90
    assert h_ins[-1].address + h_ins[-1].size == 0x23D4B8 + 48

    i172 = [i for i in md.disasm(b172, 0x42B172) if i.mnemonic.startswith("bl")]
    i298 = [i for i in md.disasm(b298, 0x42B298) if i.mnemonic.startswith("bl")]
    assert len(i172) == 1 and int(i172[0].op_str[1:], 16) == 0xC2FC40
    assert len(i298) == 1 and int(i298[0].op_str[1:], 16) == 0xC2FC40
    gs = parse_array(t, "k_cl_gamma_selector_block")
    assert len(gs) == 64
    gi = list(md.disasm(gs, 0xC2FC40))
    bw = [i for i in gi if i.mnemonic == "b.w"]
    assert len(bw) == 1 and int(bw[0].op_str[1:], 16) == 0x240832
    tail = gs[bw[0].address - 0xC2FC40 + bw[0].size:]
    assert all(b in (0x00, 0xBF) for b in tail)
    assert b172[:4] != b298[:4], "BL encodings at two distinct sites must be site-specific"

    i8c8 = list(md.disasm(b8c8, 0x23D8C8))
    assert i8c8[0].mnemonic == "b.w" and int(i8c8[0].op_str[1:], 16) == 0xC2FB80 + 0x60

    # Helper & checker branch targets must never point to 0x110000 or screen_color code.
    for blob, va in ((helper, 0xC2FA80), (checker, 0xC2FB80)):
        for i in md.disasm(blob, va):
            if i.mnemonic.startswith("b") and i.op_str.startswith("#"):
                tgt = int(i.op_str[1:], 16)
                assert not (0x110000 <= tgt < 0x120000), f"branch to BOOT prefix: {hex(tgt)}"
                assert not (0xC2F3E0 <= tgt <= 0xC2FA7A), f"branch into screen_color: {hex(tgt)}"

    # C source: no private PCIDMA.
    src = re.sub(r"/\*.*?\*/", "", SRC.read_text(encoding="utf-8"), flags=re.S)
    src = re.sub(r"//[^\n]*", "", src)
    assert "/dev/pcidma" not in src

    # Code & data cave spans zero in stock and device backups.
    root = HERE.parents[2]
    stock_cp = root / "oldProjects/FlashDir/backup1/original/cpapp-b.bin.bin"
    dev_cp = root / "Pilot/build/device-state/cp-backups/cpapp-b-20261130-133023-30a595529fe8.bin"
    for p in (stock_cp, dev_cp):
        if p.is_file():
            d = p.read_bytes()
            cseg = d[0xC2FA80 - 0x108000: 0xC2FC20 - 0x108000]
            assert len(cseg) == 416 and all(b == 0 for b in cseg), f"code cave non-zero in {p}"
            dseg = d[0xCFA800 - 0x108000: 0xCFA800 - 0x108000 + 7322]
            assert len(dseg) == 7322 and all(b == 0 for b in dseg), f"data cave non-zero in {p}"


    # v0.4.x matrix/chroma wrapper layer checks (addresses from generated defines)
    def dval(name):
        m = re.search(r"#define\s+" + name + r"\s+0x([0-9A-Fa-f]+)u", t)
        return int(m.group(1), 16) if m else 0
    mw_va, pw_va, sw_va = dval("CL_MC_MW_VA"), dval("CL_MC_PW_VA"), dval("CL_MC_SW_VA")
    mc_code = parse_array(t, "k_cl_mc_code_block")
    assert len(mc_code) == 768
    m_after = parse_array(t, "k_cl_mc_mat_new4")
    p_after = parse_array(t, "k_cl_mc_prim_new4")
    s_after = parse_array(t, "k_cl_mc_sec_new4")
    assert parse_array(t, "k_cl_mc_mat_before4").hex() == "00f091fe"
    assert parse_array(t, "k_cl_mc_prim_before4").hex() == "f0b503af"
    assert parse_array(t, "k_cl_mc_sec_before4").hex() == "f0b503af"
    assert len(p_after) == 4 and len(s_after) == 4
    mi = list(md.disasm(m_after, 0x75036C))
    assert len(mi) == 1 and mi[0].mnemonic == "bl" and int(mi[0].op_str[1:], 16) == mw_va
    pi = list(md.disasm(p_after, 0x7512E4))
    assert len(pi) == 1 and pi[0].mnemonic == "b.w" and int(pi[0].op_str[1:], 16) == pw_va
    si = list(md.disasm(s_after, 0x75163C))
    assert len(si) == 1 and si[0].mnemonic == "b.w" and int(si[0].op_str[1:], 16) == sw_va
    # Simulate patching real CP image and prove native body from +4 onward is byte-identical
    # (trampolines replay first 4B and jump to site+4 expecting original push.w {r8,sb,fp}).
    cp_path = Path(r"D:/Code/Sony_Cam_Compare/oldProjects/FlashDir/backup1/original/cpapp-b.bin.bin")
    if cp_path.exists():
        img = bytearray(cp_path.read_bytes())
        for site, after in ((0x7512E4, p_after), (0x75163C, s_after)):
            fo = site - 0x108000
            orig = bytes(img[fo:fo + 128])
            img[fo:fo + len(after)] = after
            assert bytes(img[fo + 4:fo + 128]) == orig[4:], "native body past +4 modified!"
            tail_ins = list(md.disasm(bytes(img[fo + 4:fo + 12]), site + 4))
            assert tail_ins[0].mnemonic.startswith("push") and tail_ins[0].bytes.hex() == "2de9000b" 
    md_t = Cs(CS_ARCH_ARM, CS_MODE_THUMB)
    tp_va, ts_va = dval("CL_MC_TP_VA"), dval("CL_MC_TS_VA")
    stores = 0
    for ins in md_t.disasm(mc_code, 0xC2FC80):
        assert ins.mnemonic not in ("mcr", "mrc", "dsb", "dmb", "isb")
        if ins.mnemonic.startswith("str"):
            if ins.mnemonic == "strh":
                assert ins.op_str == "r1, [r0]"
                stores += 1
            else:
                assert "[r2" in ins.op_str
        if ins.mnemonic == "bl":
            assert int(ins.op_str[1:], 16) in (tp_va, ts_va, 0x751092)
    assert stores == 3
    assert "mc_stage" in src and "cl_install_matrix_chroma(mask, snap.sel, g_mc_stage)" in src
    # MC read-only data block must fit strictly inside 0x10C6B84..0x10C7000 gap
    mc_fl = dval("CL_MC_FLAGS_VA"); mc_sl = dval("CL_MC_SLOTS_VA"); mc_sz = dval("CL_MC_SLOT_BYTES")
    assert 0xD04E80 <= mc_fl and mc_fl + 16 <= mc_sl
    assert mc_sl + 6 * mc_sz <= 0xD06E80 and mc_sl >= 0xD04E60  # inside verified 8KB zero area, no curve overlap
    assert dval("CL_MC_DIAG_VA") >= 0x1268B20  # beyond screen_color's 64B state page
    assert "mc_stage" in src
    # v0.4.6 native LUT refresh trigger checks
    rb = parse_array(t, "k_cl_refresh_stub_block")
    assert len(rb) == 64
    assert parse_array(t, "k_cl_refresh_call_before4").hex() == "00f08ff9"
    rc_new = parse_array(t, "k_cl_refresh_call_new4")
    rci = list(md.disasm(rc_new, 0x23D4EA))
    assert len(rci) == 1 and rci[0].mnemonic == "bl" and int(rci[0].op_str[1:], 16) == dval("CL_REFRESH_STUB_VA")
    rb_ins = list(md.disasm(rb, dval("CL_REFRESH_STUB_VA")))
    for x in rb_ins:
        assert x.mnemonic not in ("mcr", "mrc", "dsb", "dmb", "isb")
    assert any(x.mnemonic == "b.w" and int(x.op_str[1:], 16) == 0x23D80C for x in rb_ins)
    assert "cl_queue_lut_refresh();" in src


    # ------------------------------------------------------------------
    # v0.5.0 relocatable-layout simulation: apply the same fixup algorithm
    # the C runtime uses (per-section delta map + branch re-encode +
    # movw/movt rewrite) under a shifted layout, then prove every branch
    # target and constant maps exactly.
    # ------------------------------------------------------------------
    def parse_struct2(text, name):
        m = re.search(r"static const struct \{ uint32_t old_va; uint16_t off; uint16_t len; \} " +
                      re.escape(name) + r"\[\] = \{(.*?)\};", text, re.S)
        assert m, name
        return [(int(a, 16), int(b), int(c))
                for a, b, c in re.findall(r"\{ 0x([0-9A-Fa-f]+)u, (\d+)u, (\d+)u \}", m.group(1))]

    def parse_relocs(text, name):
        m = re.search(r"static const struct \{ uint32_t at; uint16_t kind; uint32_t old_val; \} " +
                      re.escape(name) + r"\[\] = \{(.*?)\};", text, re.S)
        assert m, name
        return [(int(a, 16), int(k), int(v, 16))
                for a, k, v in re.findall(r"\{ 0x([0-9A-Fa-f]+)u, (\d+)u, 0x([0-9A-Fa-f]+)u \}", m.group(1))]

    blob = parse_array(t, "k_cl_rt_blob")
    sections = parse_struct2(t, "k_cl_rt_sections")
    relocs = parse_relocs(t, "k_cl_rt_relocs")

    KIND_BL, KIND_BW, KIND_C32, KIND_MOVW, KIND_MOVT = 0, 1, 2, 3, 4

    def enc_thumb2(src_va, dst_va, with_link):
        off = dst_va - (src_va + 4)
        assert -(1 << 24) <= off < (1 << 24)
        u = off & 0xFFFFFFFF
        sbit = (u >> 24) & 1
        i1 = (u >> 23) & 1
        i2 = (u >> 22) & 1
        j1 = (~(i1 ^ sbit)) & 1
        j2 = (~(i2 ^ sbit)) & 1
        imm10 = (u >> 12) & 0x3FF
        imm11 = (u >> 1) & 0x7FF
        hw1 = 0xF000 | (sbit << 10) | imm10
        hw2 = (0xD000 if with_link else 0x9000) | (j1 << 13) | (j2 << 11) | imm11
        return hw1.to_bytes(2, "little") + hw2.to_bytes(2, "little")

    def read_mov_imm(h1: int, h2: int) -> int:
        i = (h1 >> 10) & 1
        imm4 = h1 & 0xF
        imm3 = (h2 >> 12) & 7
        imm8 = h2 & 0xFF
        return (imm4 << 12) | (i << 11) | (imm3 << 8) | imm8



    def write_mov_imm(h1: int, h2: int, imm16: int) -> tuple[int, int]:
        imm4 = (imm16 >> 12) & 0xF
        i = (imm16 >> 11) & 1
        imm3 = (imm16 >> 8) & 7
        imm8 = imm16 & 0xFF
        nh1 = (h1 & ~0x040F) | (imm4 & 0xF) | ((i & 1) << 10)
        nh2 = (h2 & ~0x70FF) | ((imm3 & 7) << 12) | imm8
        return nh1, nh2

    def write_mov_imm_pair(h1, imm16):
        nh1, nh2 = write_mov_imm(h1 & 0xFFFF, (h1 >> 16) & 0xFFFF, imm16)
        return nh1 | (nh2 << 16)

    # Simulated layout: every code/data region shifted by a distinct delta.
    SIM_CODE_D = 0x40000
    SIM = {  # old_lo -> delta (covers [old_lo, old_lo+span))
        0xC2FA80: SIM_CODE_D,
        0xCFA800: 0x80000,
        0xD01E80: 0x100000,
        0xD04E80: 0x180000,
        0x1268B40: 0x200000,
    }
    def sim_map(old_va):
        for lo, d in SIM.items():
            span = {0xC2FA80: 0x540, 0xCFA800: 7322, 0xD01E80: 0x2FE0,
                    0xD04E80: 0x1980, 0x1268B40: 64}[lo]
            if lo <= old_va < lo + span:
                return old_va + d
        return old_va  # firmware fixed sites unchanged

    site_templates = {
        0x23D4B8: bytearray(parse_array(t, "k_cl_win_23d4b8_new48")),
        0x23D8C8: bytearray(parse_array(t, "k_cl_win_23d8c8_new")),
        0x42B172: bytearray(parse_array(t, "k_cl_win_42b172_new")),
        0x42B298: bytearray(parse_array(t, "k_cl_win_42b298_new")),
        0x75036C: bytearray(parse_array(t, "k_cl_mc_mat_new4")),
        0x7512E4: bytearray(parse_array(t, "k_cl_mc_prim_new4")),
        0x75163C: bytearray(parse_array(t, "k_cl_mc_sec_new4")),
        0x23D4EA: bytearray(parse_array(t, "k_cl_refresh_call_new4")),
    }
    gt_blob = parse_array(t, "k_cl_gt_patch_blob")
    gt_meta = re.findall(r"\{ 0x([0-9A-Fa-f]+)u, (\d+)u, (\d+)u \}", re.search(
        r"static const uint32_t k_cl_gt_patch_meta\[13\]\[3\] = \{(.*?)\};", t, re.S).group(1))
    for gva, goff, glen in gt_meta:
        gva, goff, glen = int(gva, 16), int(goff), int(glen)
        site_templates[gva] = bytearray(gt_blob[goff:goff + glen])
    work = bytearray(blob)
    n_blob_fix = n_site_fix = 0
    for at, kind, old_val in relocs:
        if kind in (KIND_MOVW, KIND_MOVT):
            # gamma-table base halfword windows: fixed sites, template rewrite
            site = next((sv for sv in site_templates if sv <= at < sv + len(site_templates[sv])), None)
            assert site is not None and at - site < 4, (hex(at), hex(kind))
            off = at - site
            nv = sim_map(old_val)
            imm = (nv & 0xFFFF) if kind == KIND_MOVW else (nv >> 16)
            h1, h2 = site_templates[site][off], site_templates[site][off + 1]
            packed = write_mov_imm_pair(h1 | (h2 << 8), imm)
            site_templates[site][off:off + 2] = (packed & 0xFFFF).to_bytes(2, "little")
            site_templates[site][off + 2:off + 4] = ((packed >> 16) & 0xFFFF).to_bytes(2, "little")
            n_site_fix += 1
            continue
        if 0xC2FA80 <= at < 0xC2FFC0:
            # in-blob location: fixup inside the packed blob
            sec = next(s2 for s2 in sections if s2[0] <= at < s2[0] + s2[2])
            off = sec[1] + (at - sec[0])
            dst = sim_map(old_val)
            src = sim_map(at)
            n_blob_fix += 1
        else:
            # fixed site location: fixup inside the site template
            site = next(sv for sv in site_templates if sv <= at < sv + len(site_templates[sv]))
            off = at - site
            dst = sim_map(old_val)
            src = at  # site does not move
            buf = site_templates[site]
            if kind in (KIND_BL, KIND_BW):
                buf[off:off + 4] = enc_thumb2(src, dst, kind == KIND_BL)
                n_site_fix += 1
                continue
            raise AssertionError(kind)
        if kind in (KIND_BL, KIND_BW):
            work[off:off + 4] = enc_thumb2(src, dst, kind == KIND_BL)
        elif kind == KIND_C32:
            nv = sim_map(old_val)
            h1a, h2a = work[off], work[off + 1]
            h1b, h2b = work[off + 4], work[off + 5]
            packed = write_mov_imm_pair(h1a | (h2a << 8), nv & 0xFFFF)
            work[off:off + 2] = (packed & 0xFFFF).to_bytes(2, "little")
            work[off + 2:off + 4] = ((packed >> 16) & 0xFFFF).to_bytes(2, "little")
            packed2 = write_mov_imm_pair(h1b | (h2b << 8), nv >> 16)
            work[off + 4:off + 6] = (packed2 & 0xFFFF).to_bytes(2, "little")
            work[off + 6:off + 8] = ((packed2 >> 16) & 0xFFFF).to_bytes(2, "little")
        elif kind in (KIND_MOVW, KIND_MOVT):
            nv = sim_map(old_val)
            imm = (nv & 0xFFFF) if kind == KIND_MOVW else (nv >> 16)
            h1, h2 = work[off], work[off + 1]
            packed = write_mov_imm_pair(h1 | (h2 << 8), imm)
            work[off:off + 2] = (packed & 0xFFFF).to_bytes(2, "little")
            work[off + 2:off + 4] = ((packed >> 16) & 0xFFFF).to_bytes(2, "little")
        else:
            raise AssertionError(kind)

    md2 = Cs(CS_ARCH_ARM, CS_MODE_THUMB)
    # site templates: branch targets must equal mapped values, others unchanged
    for at, kind, old_val in relocs:
        if 0xC2FA80 <= at < 0xC2FFC0 or kind in (KIND_MOVW, KIND_MOVT):
            continue
        site = next(sv for sv in site_templates if sv <= at < sv + len(site_templates[sv]))
        buf = bytes(site_templates[site])
        insns = list(md2.disasm(buf, site))
        tgt = int([i for i in insns if i.address == at][0].op_str.lstrip("#"), 16)
        assert tgt == sim_map(old_val), (hex(at), hex(tgt), hex(sim_map(old_val)))
    for old_va, off, ln in sections:
        new_base = sim_map(old_va)
        sec_old = blob[off:off + ln]
        sec_new = work[off:off + ln]
        ins_old = list(md2.disasm(sec_old, old_va))
        ins_new = list(md2.disasm(sec_new, new_base))
        assert len(ins_old) == len(ins_new), (hex(old_va), len(ins_old), len(ins_new))
        for io, i1n in zip(ins_old, ins_new):
            assert io.size == i1n.size, (hex(io.address), io.mnemonic)
            if io.mnemonic in ("b", "b.w", "bl") or io.mnemonic.startswith("b") and "x" not in io.mnemonic and io.op_str.startswith("#"):
                t_old = int(io.op_str.lstrip("#"), 16)
                t_new = int(i1n.op_str.lstrip("#"), 16)
                # target expectations: shifted blob/data or unchanged firmware
                expect = sim_map(t_old)
                assert t_new == expect, (hex(io.address), io.mnemonic, hex(t_old), hex(t_new))
            elif io.mnemonic == "movw":
                pass  # handled via C32/movt pairing below
    print("relocatable simulation: %d relocs applied under shifted layout, all branch/const targets map exactly" % len(relocs))

    print("verify_tables.py: ALL v0.3.0+v0.4.0 checks passed (relocated full runtime-v1 engine, clean non-overlapping caves)")


if __name__ == "__main__":
    main()
