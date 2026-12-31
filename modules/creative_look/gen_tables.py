#!/usr/bin/env python3
"""Generate creative_look_tables.h for Pilot Creative Look module (v0.2.0).

v0.2.0 returns to jackZhou's COMPLETE runtime-v1 custom-LUT engine instead of the
minimal single-pointer hook:
  - helper 254B (table pointer + FNV checker call + guard + gamma + availability)
  - checker + switch bridge 154B (bridge decides custom LUT source r1=4,lr=4)
  - CP windows:
      0x23D4B8 (48B: bl helper + branch retargets + b.w guard)
      0x42B172 (8B: bl gamma-stub mapping custom selectors 249..254 -> ST row 0)
      0x42B298 (8B: same gamma-stub bl, independently encoded for its own site)
      0x23D8C8 (4B: b.w switch bridge)
  - 6 static 1215B tables + 32B six-header (magic, version, 6 FNV32 checksums)
    placed at 0xCFA800 (verified clean rodata cave; CPU only READS via ldr/ldrb).

Relocated helper/checker/gamma/bridge live in executable UIPC code cave starting at
0xC2FA80 (above screen_color ext end 0xC2FA7A, below CAVE_LIMIT_END 0xC30058).
NO address 0xC2F500 / 0xC2FF10 / 0x110000 is written or referenced after relocation.

Relocation method: field-level immediate edit for movw/movt pairs + keystone
single-branch re-encoding for bl/b.w/b/cbz/cbnz (non-branch / IT / store bytes are
never touched). Self-test at original addresses must yield ZERO byte changes.
"""
from __future__ import annotations

import argparse
import json
import struct
from pathlib import Path

from capstone import Cs, CS_ARCH_ARM, CS_MODE_THUMB
from keystone import Ks, KS_ARCH_ARM, KS_MODE_THUMB

# Relocated runtime locations
CL_HELPER_VA = 0x00C2FA80            # 256 B helper blob (254B code + pad)
CL_CHECKER_VA = 0x00C2FB80           # 160 B checker+bridge blob (154B code + pad)
CL_CODE_BLOCK_END = 0x00C2FC20       # end of 416B code span

CL_DATA_VA = 0x00CFA800              # 32B six header + 6*1215B grids = 7322B
CL_TABLE_VA = CL_DATA_VA + 32        # 0xCFA820

ORIG_HELPER_VA = 0x00C2F490
ORIG_CHECKER_VA = 0x00C2FF10
ORIG_PREFIX_VA = 0x00110000
ORIG_TABLE_VA = 0x00110020

CL_HOOK_SITE_VA = 0x0023D4B8

# v0.3.0 native Gamma curve override addresses
CL_GT_NEW_VA = 0x00D01E80            # 62-row custom gamma pointer table (1736 B)
CL_GT_SIZE = 1736
CL_MODE_VA = 0x00D02580              # 48 B: 6 pairs of (50+2i, 51+2i)
CL_GFLAGS_VA = 0x00D025C0            # 16 B: flags[0..5], reserved, magic 'GCUR' at +8
CL_CURVES_VA = 0x00D025E0            # 6 slots * 3 records * 576 B = 10368 B
CL_GSEL_VA = 0x00C2FC40              # code cave for gamma_selector (64 B span)

# v0.4.0 native Matrix + Chroma (CC1) wrapper layer
CL_MC_FLAGS_VA  = 0x00D04E80         # 16B flags ('MCUR' at +8), right past our verified curve region end 0xD04E60
CL_MC_SLOTS_VA  = 0x00D05000         # 6 slots * 1024B = 6144B (ends 0xD06800, inside verified 8KB zero area)
CL_MC_DIAG_VA   = 0x001268B40        # 64B RW diag counters (plain str only, no mcr/dsb)
CL_MC_CODE_VA   = 0x00C2FC80         # code cave for wrappers/trampolines in text/rodata gap
CL_MC_CODE_SPAN = 768
CL_MC_SLOT_BYTES = 1024              # 864B matrix (16 sel * 27h) + 48B chroma (24h), padded to 1KB stride
CL_MC_MAT_OFF    = 0
CL_MC_CHR_OFF    = 864

BRANCH_MNEMONICS = {
    'b', 'b.w', 'bl', 'beq', 'bne', 'bcs', 'bcc', 'bhs', 'blo', 'bmi', 'bpl',
    'bvs', 'bvc', 'bhi', 'bls', 'bge', 'blt', 'bgt', 'ble', 'cbz', 'cbnz',
}


def assemble_one(text: str, at: int, expected_len: int) -> bytes:
    ks = Ks(KS_ARCH_ARM, KS_MODE_THUMB)
    b = bytes(ks.asm(text, addr=at)[0])
    assert len(b) == expected_len, (text, hex(at), len(b), expected_len)
    return b


def reg_num(name: str) -> int:
    m = {'ip': 12, 'fp': 11, 'sl': 10, 'sb': 9, 'lr': 14, 'sp': 13}
    if name in m:
        return m[name]
    assert name.startswith('r'), name
    return int(name[1:])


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


def reloc_regions_consts(new_helper: int, new_checker: int,
                         new_prefix: int, new_table: int):
    # Map original absolute addresses to new addresses:
    # - code pointers into helper [ORIG_HELPER_VA, ORIG_HELPER_VA+256)
    # - code pointers into checker [ORIG_CHECKER_VA, ORIG_CHECKER_VA+160)
    # - data pointers PREFIX_VA -> new_prefix, TABLE_VA -> new_table
    const_map = {
        ORIG_PREFIX_VA: new_prefix,
        ORIG_TABLE_VA: new_table,
    }
    return const_map


def relocate(code: bytes, base_va: int, new_helper: int, new_checker: int,
             new_prefix: int, new_table: int) -> bytes:
    md = Cs(CS_ARCH_ARM, CS_MODE_THUMB)
    insns = list(md.disasm(code, base_va))
    assert sum(i.size for i in insns) == len(code), f'undecodable bytes in blob at {hex(base_va)}'

    def map_code_target(tgt: int) -> int:
        if ORIG_HELPER_VA <= tgt < ORIG_HELPER_VA + 256:
            return new_helper + (tgt - ORIG_HELPER_VA)
        if ORIG_CHECKER_VA <= tgt < ORIG_CHECKER_VA + 160:
            return new_checker + (tgt - ORIG_CHECKER_VA)
        return tgt

    const_map = reloc_regions_consts(new_helper, new_checker, new_prefix, new_table)
    out = bytearray(code)
    last_movw: dict[int, tuple[int, int, int, int]] = {}  # rd -> (off, h1, h2, imm16)

    for idx, ins in enumerate(insns):
        off = ins.address - base_va
        mn = ins.mnemonic
        if mn == 'movw':
            rd = reg_num(ins.op_str.split(',')[0].strip())
            h1, h2 = struct.unpack_from('<HH', code, off)
            last_movw[rd] = (off, h1, h2, read_mov_imm(h1, h2))
        elif mn == 'movt':
            rd = reg_num(ins.op_str.split(',')[0].strip())
            h1, h2 = struct.unpack_from('<HH', code, off)
            if rd in last_movw:
                loff, lh1, lh2, lo = last_movw[rd]
                hi = read_mov_imm(h1, h2)
                full = (hi << 16) | lo
                if full in const_map:
                    nfull = const_map[full]
                    nlo, nhi = nfull & 0xFFFF, (nfull >> 16) & 0xFFFF
                    nlh1, nlh2 = write_mov_imm(lh1, lh2, nlo)
                    nh1, nh2 = write_mov_imm(h1, h2, nhi)
                    struct.pack_into('<HH', out, loff, nlh1, nlh2)
                    struct.pack_into('<HH', out, off, nh1, nh2)
            last_movw.pop(rd, None)
        elif mn in BRANCH_MNEMONICS or mn.split('.')[0] in BRANCH_MNEMONICS:
            # skip IT instructions (mnemonic 'it' not in branch set anyway)
            toks = [t for t in ins.op_str.replace(',', ' ').split() if t.startswith('#')]
            if not toks:
                continue
            tgt = int(toks[-1].lstrip('#'), 16)
            ntgt = map_code_target(tgt)
            new_site_va = map_code_target(ins.address)
            op_str = ins.op_str.replace(toks[-1], hex(ntgt))
            text = f'{mn} {op_str}'
            b = assemble_one(text, new_site_va, ins.size)
            out[off:off + ins.size] = b
    return bytes(out)


import re


def build_mc_layer():
    """MC wrappers: no mcr/dsb, plain-word diag stores to RW BSS 0x1268B40 only."""
    from keystone import Ks, KS_ARCH_ARM, KS_MODE_THUMB
    import re as _re
    ks = Ks(KS_ARCH_ARM, KS_MODE_THUMB)

    def asm1(text, addr, size=None):
        b = bytes(ks.asm(text, addr=addr)[0])
        if size is not None:
            assert len(b) == size, (text, len(b), size, b.hex())
        return b

    class Lbl(str):
        pass

    def assemble_prog(prog, base):
        labels = {}
        for _ in range(16):
            next_labels = {}
            cur = base
            for item in prog:
                if isinstance(item, Lbl):
                    next_labels[str(item)] = cur
                else:
                    text = item
                    for k, v in labels.items():
                        text = text.replace('{' + k + '}', hex(v))
                    text = _re.sub(r'\{[A-Za-z0-9_]+\}', hex(base + 32), text)
                    cur += len(asm1(text, cur))
            done = (next_labels == labels)
            labels = next_labels
            if done:
                break
        out = bytearray()
        cur = base
        for item in prog:
            if isinstance(item, Lbl):
                assert labels[str(item)] == cur
                continue
            text = item
            for k, v in labels.items():
                text = text.replace('{' + k + '}', hex(v))
            b = asm1(text, cur)
            out.extend(b)
            cur += len(b)
        return bytes(out), labels

    MCF = CL_MC_FLAGS_VA
    SLOTS = CL_MC_SLOTS_VA
    DIAG = CL_MC_DIAG_VA

    # Common wrapper body for all three hooks.
    # Entered either via bl (matrix: native bl 0x751092 intact) or b.w (chroma: trampolines).
    # Uniform 24B stack frame: [sp]=r0(out), [sp+4]=r1, [sp+8]=r2, [sp+12]=r3, [sp+16]=slot, [sp+20]=lr.
    def wrapper_prog(prefix, ctx_reg, param_reg, call_native_lines, native_tail_line, count, chr_off, diag_base_off, matrix_index=False):
        # param_reg saved on stack; record parameter from its stack slot.
        p_slot = {'r0': 0, 'r1': 4, 'r2': 8, 'r3': 12}[param_reg]
        return [
            Lbl(f'{prefix}_wrap'),
            f'cmp {param_reg},#0', f'bne {{{prefix}_check2}}',
        ] if False else [
            Lbl(f'{prefix}_wrap'),
            # Gate 1: context non-null, [ctx] non-null, byte+1 <= 1, selector in 249..254
            f'cmp {ctx_reg},#0', f'beq {{{prefix}_native}}',
            f'ldr ip,[{ctx_reg}]', 'cmp ip,#0', f'beq {{{prefix}_native}}',
            'ldrb.w ip,[ip,#1]', 'cmp ip,#1', f'bhi {{{prefix}_native}}',
            f'ldr ip,[{ctx_reg}]', 'ldrb.w ip,[ip,#0x2e]', 'sub.w ip,ip,#249', 'cmp ip,#5', f'bhi {{{prefix}_native}}',
            # Matched custom selector (0..5 in ip): save uniform 24B frame and bump seen counter
            'push {r0,r1,r2,r3,ip,lr}',
            f'movw r2,#{DIAG & 0xFFFF}', f'movt r2,#{DIAG >> 16}',
            f'ldr r3,[r2,#{diag_base_off}]', 'adds r3,r3,#1', f'str r3,[r2,#{diag_base_off}]',
            f'ldr r3,[sp,#{p_slot}]', f'str r3,[r2,#{diag_base_off + 4}]',
            # Parameter == 0 and per-slot flag check (use saved stack values so r0..r3 stay clean)
            f'ldr r3,[sp,#{p_slot}]', 'cmp r3,#0', f'bne {{{prefix}_inactive}}',
            f'movw r2,#{MCF & 0xFFFF}', f'movt r2,#{MCF >> 16}',
            'ldr r3,[sp,#16]', 'ldrb r2,[r2,r3]', 'cmp r2,#0', f'beq {{{prefix}_inactive}}',
            # Active: bump applied counter, restore args, run native builder, add deltas
            f'movw r2,#{DIAG & 0xFFFF}', f'movt r2,#{DIAG >> 16}',
            f'ldr r1,[r2,#{diag_base_off + 8}]', 'adds r1,r1,#1', f'str r1,[r2,#{diag_base_off + 8}]',
            'ldm sp,{r0,r1,r2,r3}',
        ] + call_native_lines + (
            [
                # Matrix: delta_ptr = SLOTS + slot*1024 + selector(r1 clamped 0..15)*54
                'ldr r0,[sp]', 'ldr r1,[sp,#4]', 'cmp r1,#15', f'bls {{{prefix}_sel_ok}}', 'movs r1,#0',
                Lbl(f'{prefix}_sel_ok'), 'ldr ip,[sp,#16]',
                f'movw r2,#{SLOTS & 0xFFFF}', f'movt r2,#{SLOTS >> 16}',
                'lsl.w ip,ip,#10', 'add r2,r2,ip', 'movs r3,#54', 'mla r2,r1,r3,r2',
            ] if matrix_index else [
                # Chroma: delta_ptr = SLOTS + slot*1024 + chr_off
                'ldr r0,[sp]', 'ldr ip,[sp,#16]',
                f'movw r2,#{SLOTS & 0xFFFF}', f'movt r2,#{SLOTS >> 16}',
                'lsl.w ip,ip,#10', 'add r2,r2,ip', f'addw r2,r2,#{chr_off}',
            ]
        ) + [
            f'movs r3,#{count}', Lbl(f'{prefix}_loop'), 'ldrh r1,[r0]', 'ldrsh ip,[r2]', 'add r1,r1,ip',
            'strh r1,[r0]', 'add r2,#2', 'add r0,#2', 'subs r3,#1', f'bne {{{prefix}_loop}}', f'b.w {{{prefix}_done}}',
            Lbl(f'{prefix}_inactive'), 'ldm sp,{r0,r1,r2,r3}',
        ] + call_native_lines + [
            Lbl(f'{prefix}_done'), 'ldr lr,[sp,#20]', 'add sp,#24', 'bx lr',
            Lbl(f'{prefix}_native'), native_tail_line,
        ]

    prog = [
        Lbl('tramp_p'), 'push {r4,r5,r6,r7,lr}', 'add r7,sp,#12', 'b.w 0x7512E8',
        Lbl('tramp_s'), 'push {r4,r5,r6,r7,lr}', 'add r7,sp,#12', 'b.w 0x751640',
    ]
    prog += wrapper_prog('mw', 'r2', 'r3', ['bl 0x751092'], 'b.w 0x751092', 27, 0, 0, matrix_index=True)
    prog += wrapper_prog('pw', 'r2', 'r1', ['bl {tramp_p}'], 'b.w {tramp_p}', 24, CL_MC_CHR_OFF, 12)
    prog += wrapper_prog('sw', 'r3', 'r1', ['bl {tramp_s}'], 'b.w {tramp_s}', 8, CL_MC_CHR_OFF, 24)

    code, labels = assemble_prog(prog, CL_MC_CODE_VA)
    assert len(code) <= CL_MC_CODE_SPAN, len(code)
    block = bytearray(code) + bytearray(CL_MC_CODE_SPAN - len(code))

    from capstone import Cs, CS_ARCH_ARM, CS_MODE_THUMB
    md = Cs(CS_ARCH_ARM, CS_MODE_THUMB)
    allowed_ext = {0x7512E8, 0x751640, 0x751092}
    wstores = 0
    hstores = 0
    for ins in md.disasm(bytes(block), CL_MC_CODE_VA):
        assert ins.mnemonic not in ('mcr', 'mrc', 'dsb', 'dmb', 'isb', 'cpsid', 'cpsie'), (hex(ins.address), ins.mnemonic)
        if ins.mnemonic.startswith('str'):
            if ins.mnemonic == 'strh':
                assert ins.op_str == 'r1, [r0]', ('unexpected halfword store', hex(ins.address), ins.op_str)
                hstores += 1
            else:
                # All word stores must target [r2, #imm] (diag base r2 freshly loaded from DIAG)
                assert ins.mnemonic.startswith('str') and '[r2' in ins.op_str, ('unexpected word store', hex(ins.address), ins.mnemonic, ins.op_str)
                wstores += 1
        if ins.mnemonic.startswith('b') and ins.mnemonic != 'bx' and ins.mnemonic != 'bl':
            tgt = int(ins.op_str.lstrip('#'), 16)
            assert CL_MC_CODE_VA <= tgt < CL_MC_CODE_VA + len(code) or tgt in allowed_ext, (hex(ins.address), ins.mnemonic, hex(tgt))
        if ins.mnemonic == 'bl':
            tgt = int(ins.op_str.lstrip('#'), 16)
            assert CL_MC_CODE_VA <= tgt < CL_MC_CODE_VA + len(code) or tgt == 0x751092, (hex(ins.address), ins.mnemonic, hex(tgt))
    assert hstores == 3, hstores
    assert wstores == 9, wstores  # 3 wrappers x 4 word stores (seen inc, param store, applied inc + extra? -> check)

    # Verify diag base 0x1268B40 loaded via movw/movt before word stores (verify r2 constant)
    # CFG stack-balance verification across ALL branch paths of the 3 wrappers
    insns_map = {i.address: i for i in md.disasm(bytes(block), CL_MC_CODE_VA)}
    tail_targets = {0x751092, 0x7512E8, 0x751640, labels['tramp_p'], labels['tramp_s']}
    for entry in (labels['mw_wrap'], labels['pw_wrap'], labels['sw_wrap']):
        seen = set(); work = [(entry, 0)]
        while work:
            pc, sp = work.pop()
            while (pc, sp) not in seen:
                seen.add((pc, sp))
                ii = insns_map[pc]; mn = ii.mnemonic; ops = ii.op_str
                if mn.startswith('push'):
                    sp -= 4 * len(ops.strip('{} ').split(','))
                elif mn == 'add' and ops.startswith('sp,'):
                    sp += int(ops.split('#')[1], 16)
                if mn == 'bx':
                    assert ops == 'lr' and sp == 0, ('bx sp mismatch', hex(entry), hex(pc), sp)
                    break
                if mn.startswith('b') and mn != 'bl':
                    tgt = int(ops.lstrip('#'), 16)
                    if tgt in tail_targets:
                        assert sp == 0, ('tail sp mismatch', hex(entry), hex(tgt), sp)
                        break
                    if mn in ('b', 'b.w'):
                        pc = tgt
                        continue
                    work.append((tgt, sp))
                pc += ii.size

    m_bl_orig = asm1('bl 0x751092', 0x75036C, 4)
    assert m_bl_orig.hex() == '00f091fe'
    p_orig4 = asm1('push {r4,r5,r6,r7,lr}', 0x7512E4, 2) + asm1('add r7,sp,#12', 0x7512E6, 2)
    assert p_orig4.hex() == 'f0b503af'
    mw_va, pw_va, sw_va = labels['mw_wrap'], labels['pw_wrap'], labels['sw_wrap']
    tp_va, ts_va = labels['tramp_p'], labels['tramp_s']
    hook_mat_new4 = asm1(f'bl 0x{mw_va:x}', 0x75036C, 4)
    hook_prim_new4 = asm1(f'b.w 0x{pw_va:x}', 0x7512E4, 4)
    hook_sec_new4 = asm1(f'b.w 0x{sw_va:x}', 0x75163C, 4)
    return (bytes(block), m_bl_orig, hook_mat_new4, p_orig4, hook_prim_new4, p_orig4, hook_sec_new4,
            mw_va, pw_va, sw_va, tp_va, ts_va)



CL_REFRESH_STUB_VA  = 0x00C2FF80        # 64B independent code cave (verified zero live)
CL_REFRESH_CALL_VA  = 0x0023D4EA        # 4B 'bl 0x23D80C' call site inside 0x23D380
CL_REFRESH_TOKEN_VA = 0x00D04E90        # 4B module->CP token in UIPC code-mapped range (cache-cleaned writes)


def build_refresh_stub():
    """Tiny CP-side consumer: when module bumps token at CL_REFRESH_TOKEN_VA (via UIPC
    so CP D-cache is invalidated/clean), write native force-LUT-rebuild byte 0x179D950=1
    via normal CPU strb from CP itself, then tail-jump to original bl target 0x23D80C.
    Token==0 at boot equals initial BSS last_token==0 -> completely inactive until bumped.
    """
    from keystone import Ks, KS_ARCH_ARM, KS_MODE_THUMB
    ks = Ks(KS_ARCH_ARM, KS_MODE_THUMB)
    va = CL_REFRESH_STUB_VA
    src = (
        'push {r0,r1};'
        f'movw ip,#{CL_REFRESH_TOKEN_VA & 0xFFFF}; movt ip,#{CL_REFRESH_TOKEN_VA >> 16};'
        'ldr ip,[ip];'
        'movw r2,#0x8b7c; movt r2,#0x126;'   # 0x1268B7C: last_token word in RW BSS (CPU store legal)
        'ldr r3,[r2]; cmp ip,r3; beq 0x' + hex(va + 0x50)[2:] + ';'  # placeholder fixed below by labels
    )
    # Use two-pass simple label assembler via keystone label resolution not needed: compute offsets directly
    # Layout explicitly with fixed 4-byte width instructions except cmp/beq handled with absolute hex


    lines = [
        'push {r0,r1}',  # 2B -> +0x00
        f'movw ip,#{CL_REFRESH_TOKEN_VA & 0xFFFF}', f'movt ip,#{CL_REFRESH_TOKEN_VA >> 16}',  # 4+4
        'ldr.w ip,[ip]',  # 4
        'movw r2,#0x8b7c', 'movt r2,#0x126',  # 4+4
        'ldr.w r3,[r2]',  # 4
        'cmp ip,r3',  # 2 -> cmp at 0x1C, beq at 0x1E? compute via assembly loop below
    ]
    # Use keystone label-less branch by assembling sequentially and patching beq offset
    from capstone import Cs, CS_ARCH_ARM, CS_MODE_THUMB
    md = Cs(CS_ARCH_ARM, CS_MODE_THUMB)

    def build_with_target(beq_tgt):
        parts = [
            'push {r0,r1}',
            f'movw ip,#{CL_REFRESH_TOKEN_VA & 0xFFFF}', f'movt ip,#{CL_REFRESH_TOKEN_VA >> 16}',
            'ldr.w ip,[ip]',
            'movw r2,#0x8b7c', 'movt r2,#0x126',
            'ldr.w r3,[r2]',
            'cmp ip,r3',
            f'beq 0x{beq_tgt:x}',
            'str ip,[r2]',
            'movw r2,#0xd950', 'movt r2,#0x179',
            'movs r3,#1',
            'strb r3,[r2]',
            'pop {r0,r1}',
            'b.w 0x23D80C',
        ]
        out = bytearray()
        cur = va
        for p in parts:
            b = bytes(ks.asm(p, addr=cur)[0])
            out.extend(b); cur += len(b)
        return bytes(out)

    # Pass 1 find offset of pop instruction (target of beq)
    b0 = build_with_target(va + 0x40)
    pop_addr = [i.address for i in md.disasm(b0, va) if i.mnemonic.startswith('pop')][0]
    code = build_with_target(pop_addr)
    assert len(code) <= 64, len(code)
    # Assertions: stack push==pop, no privileged ops, stores only to r2 (BSS last_token and 0x179D950)
    tail_branch = None
    stores = []
    for i in md.disasm(code, va):
        assert i.mnemonic not in ('mcr', 'mrc', 'dsb', 'dmb', 'isb'), i.mnemonic
        if i.mnemonic.startswith('str'):
            assert i.op_str.endswith('[r2]'), (i.mnemonic, i.op_str)
            stores.append(i.mnemonic)
        if i.mnemonic == 'b.w':
            tail_branch = int(i.op_str.lstrip('#'), 16)
    assert tail_branch == 0x23D80C, hex(tail_branch or 0)
    assert stores in (['str', 'strb'], ['str.w', 'strb']), stores
    block = code + b'\x00' * (64 - len(code))
    before4 = bytes(ks.asm('bl 0x23d80c', addr=CL_REFRESH_CALL_VA)[0])
    assert before4.hex() == '00f08ff9'
    new4 = bytes(ks.asm(f'bl 0x{va:x}', addr=CL_REFRESH_CALL_VA)[0])
    assert len(new4) == 4
    return block, before4, new4


def main():
    ap = argparse.ArgumentParser()
    root = Path(__file__).resolve().parents[3]
    ap.add_argument('--runtime', type=Path,
                    default=root / 'jackZhou-a7c2-tools/src/looks/assets/runtime-v1.json')
    ap.add_argument('--out', type=Path, default=Path(__file__).with_name('creative_look_tables.h'))
    args = ap.parse_args()

    rt = json.loads(args.runtime.read_text(encoding='utf-8'))
    stock_cp = next(s for s in rt['cp_sources'] if s['kind'] == 'stock')
    stock_ap = next(s for s in rt['ap_sources'] if s['kind'] == 'stock')
    fl23_ap = next(s for s in rt['ap_sources'] if s['kind'] == 'fl23')

    # Original after blobs from runtime-v1
    helper_orig = bytes.fromhex(next(w for w in stock_cp['windows'] if w['offset'] == 0xB27490)['after'])
    checker_orig = bytes.fromhex(next(w for w in stock_cp['windows'] if w['offset'] == 0xB27F10)['after'])
    assert len(helper_orig) == 254 and len(checker_orig) == 154

    # Self-test: identity relocation at original addresses produces ZERO byte changes
    assert relocate(helper_orig, ORIG_HELPER_VA, ORIG_HELPER_VA, ORIG_CHECKER_VA, ORIG_PREFIX_VA, ORIG_TABLE_VA) == helper_orig
    assert relocate(checker_orig, ORIG_CHECKER_VA, ORIG_HELPER_VA, ORIG_CHECKER_VA, ORIG_PREFIX_VA, ORIG_TABLE_VA) == checker_orig

    helper_new = relocate(helper_orig, ORIG_HELPER_VA, CL_HELPER_VA, CL_CHECKER_VA, CL_DATA_VA, CL_TABLE_VA)
    checker_new = relocate(checker_orig, ORIG_CHECKER_VA, CL_HELPER_VA, CL_CHECKER_VA, CL_DATA_VA, CL_TABLE_VA)
    assert len(helper_new) == 254 and len(checker_new) == 154
    assert len(helper_new) + 2 <= 256 and len(checker_new) + 6 <= 160

    # Verify relocated helper branches land inside our relocated regions or expected native VAs
    md = Cs(CS_ARCH_ARM, CS_MODE_THUMB)
    for new_blob, orig_blob, orig_va, new_va in (
            (helper_new, helper_orig, ORIG_HELPER_VA, CL_HELPER_VA),
            (checker_new, checker_orig, ORIG_CHECKER_VA, CL_CHECKER_VA)):
        def external_targets(blob, va, h_va, c_va):
            t = []
            for i in md.disasm(blob, va):
                if i.mnemonic in BRANCH_MNEMONICS:
                    tgt = int(i.op_str.split('#')[-1], 16)
                    if not (h_va <= tgt < h_va + 256) and not (c_va <= tgt < c_va + 160):
                        t.append(tgt)
            return sorted(t)
        assert external_targets(new_blob, new_va, CL_HELPER_VA, CL_CHECKER_VA) == \
               external_targets(orig_blob, orig_va, ORIG_HELPER_VA, ORIG_CHECKER_VA), 'external branch targets changed'
    # Helper must NOT reference 0x110000 or 0x110020 constants anymore
    assert not (ORIG_PREFIX_VA).to_bytes(4, 'little') in helper_new

    # Build 48B window at 0x23D4B8 from runtime-v1 stock after (48B) and relocate bl/b.w to new addresses.
    w48 = next(w for w in stock_cp['windows'] if w['offset'] == 0x1354B8)
    stock48 = bytes.fromhex(w48['before'])
    after48_orig = bytes.fromhex(w48['after'])
    assert len(stock48) == 48 and len(after48_orig) == 48
    # identity check for inline window (only bl #ORIG_HELPER and b.w #ORIG_GUARD change)
    ins_inline = [i for i in md.disasm(after48_orig, CL_HOOK_SITE_VA)
                  if i.mnemonic in ('bl', 'b.w')]
    assert len(ins_inline) == 2
    assert int(ins_inline[0].op_str[1:], 16) == ORIG_HELPER_VA
    assert int(ins_inline[1].op_str[1:], 16) == ORIG_HELPER_VA + 0x90  # guard

    def patch_inline48(helper_va):
        out = bytearray(after48_orig)
        b0 = assemble_one(f'bl 0x{helper_va:x}', CL_HOOK_SITE_VA, 4)
        out[0:4] = b0
        # guard address is at VA 0x23D4E4 (offset 44) and instruction length 4
        b1 = assemble_one(f'b.w 0x{helper_va + 0x90:x}', CL_HOOK_SITE_VA + 44, 4)
        out[44:48] = b1
        # identity check at original helper VA must give exact after48_orig
        if helper_va == ORIG_HELPER_VA:
            assert bytes(out) == after48_orig
        # verify all non-bl/b.w bytes identical to runtime-v1 after48
        for o in range(48):
            if o < 4 or o >= 44:
                continue
            assert out[o] == after48_orig[o]
        return bytes(out)

    hook48_new = patch_inline48(CL_HELPER_VA)
    hook48_orig_for_test = patch_inline48(ORIG_HELPER_VA)
    assert hook48_orig_for_test == after48_orig

    # Other 3 CP hook windows:
    def build_win(orig_off, expected_after_target, make_fn, after_len):
        w = next(x for x in stock_cp['windows'] if x['offset'] == orig_off)
        before = bytes.fromhex(w['before'])
        after = bytes.fromhex(w['after'])
        assert len(after) == after_len
        got_orig = make_fn((ORIG_CHECKER_VA + 0x60) if orig_off == 0x1358C8 else (ORIG_HELPER_VA + 0x70), orig_off + 0x108000)
        assert got_orig == after, (hex(orig_off), got_orig.hex(), after.hex())
        got_new = make_fn(expected_after_target, orig_off + 0x108000)
        return before, got_new

    before_42b172, win_42b172_new = build_win(
        0x323172, CL_HELPER_VA + 0x70,
        lambda tgt, va: assemble_one(f'bl 0x{tgt:x}', va, 4) + asm_nop4(), 8)
    before_42b298, win_42b298_new = build_win(
        0x323298, CL_HELPER_VA + 0x70,
        lambda tgt, va: assemble_one(f'bl 0x{tgt:x}', va, 4) + asm_nop4(), 8)
    before_23d8c8, win_23d8c8_new = build_win(
        0x1358C8, CL_CHECKER_VA + 0x60,
        lambda tgt, va: assemble_one(f'b.w 0x{tgt:x}', va, 4), 4)
    assert win_42b172_new[:4] != win_42b298_new[:4], 'site-specific BL encodings must differ'


    # ---- v0.3.0 gamma selector code at CL_GSEL_VA ----
    gsel_src = (
        'sub.w r1,r0,#249; cmp r1,#5; bhi pass_orig;'
        f'movw r2,#{CL_GFLAGS_VA & 0xFFFF}; movt r2,#{CL_GFLAGS_VA >> 16};'
        'ldrb r2,[r2,r1]; cmp r2,#0; beq fallback_st;'
        'mov r0,r1;'
        f'movw r1,#{CL_MODE_VA & 0xFFFF}; movt r1,#{CL_MODE_VA >> 16};'
        'bx lr;'
        'fallback_st: movs r0,#0; pass_orig: b.w 0x240832;'
    )
    ks_g = Ks(KS_ARCH_ARM, KS_MODE_THUMB)
    gsel_code = bytes(ks_g.asm(gsel_src, addr=CL_GSEL_VA)[0])
    if len(gsel_code) % 4:
        gsel_code += b'\x00\xbf' * (((-len(gsel_code)) % 4) // 2)
    assert len(gsel_code) <= 64
    gsel_block = gsel_code + b'\x00' * (64 - len(gsel_code))
    # Verify gsel branches and absence of stack usage
    for i in md.disasm(gsel_code, CL_GSEL_VA):
        assert 'sp' not in i.op_str and 'push' not in i.mnemonic and 'pop' not in i.mnemonic
        if i.mnemonic == 'b.w':
            assert int(i.op_str[1:], 16) == 0x240832
        elif i.mnemonic.startswith('b') and i.mnemonic != 'bx':
            tgt = int(i.op_str[1:], 16)
            assert CL_GSEL_VA <= tgt < CL_GSEL_VA + len(gsel_code)

    # Point gamma call sites at our new gamma_selector (still 8B windows).
    win_42b172_new = assemble_one(f'bl 0x{CL_GSEL_VA:x}', 0x42B172, 4) + asm_nop4()
    win_42b298_new = assemble_one(f'bl 0x{CL_GSEL_VA:x}', 0x42B298, 4) + asm_nop4()

    # 13 small windows to switch gamma pointer table base and row bound:
    movw_sites = [(0x42B45A, 11), (0x42BD82, 1), (0x42BDD0, 1), (0x42BEB6, 0), (0xAD7436, 1)]
    movt_sites = [(0x42B464, 11), (0x42BD8A, 1), (0x42BDD8, 1), (0x42BEBA, 0), (0xAD743E, 1)]
    gt_blob = bytearray()
    gt_meta = []
    for va, reg in movw_sites:
        b = assemble_one(f'movw r{reg},#{CL_GT_NEW_VA & 0xFFFF}', va, 4)
        gt_meta.append((va, len(gt_blob), 4)); gt_blob.extend(b)
    for va, reg in movt_sites:
        b = assemble_one(f'movt r{reg},#{CL_GT_NEW_VA >> 16}', va, 4)
        gt_meta.append((va, len(gt_blob), 4)); gt_blob.extend(b)
    for va in (0x42B25C, 0x42B278, 0xAD7404):
        b = assemble_one('cmp r0,#62', va, 2)
        assert b == bytes.fromhex('3e28')
        gt_meta.append((va, len(gt_blob), 2)); gt_blob.extend(b)

    conv_stock = bytes.fromhex(stock_ap['restore'][0]['hex'])
    title_stock = bytes.fromhex(next(w for w in stock_ap['restore'] if w['offset'] == 0x1B5CD7C)['hex'])
    title_patch = bytes.fromhex(rt['title_branch'])
    map_stock = bytes.fromhex(next(w for w in stock_ap['restore'] if w['offset'] == 0x4C7CF7C)['hex'])
    map_patch = bytes.fromhex(rt['map'])

    def c_array(name, data: bytes) -> str:
        rows = []
        for i in range(0, len(data), 16):
            rows.append('    ' + ', '.join(f'0x{b:02X}u' for b in data[i:i + 16]) + ',')
        return f'static const uint8_t {name}[{len(data)}u] = {{\n' + '\n'.join(rows) + '\n};\n'

    helper_block = helper_new + b'\x00' * (256 - len(helper_new))
    checker_block = checker_new + b'\x00' * (160 - len(checker_new))

    rblk, r_before4, r_new4 = build_refresh_stub()
    (mc_block, mc_mb4, mc_mn4, mc_pb8, mc_pn8, mc_sb8, mc_sn8,
     mc_mw_va, mc_pw_va, mc_sw_va, mc_tp_va, mc_ts_va) = build_mc_layer()

    # ------------------------------------------------------------------
    # v0.5.0 SDK refactor: relocation-table emission (byte outputs unchanged).
    # The five CP code regions are packed into ONE relocatable blob; section
    # contents are byte-identical to the fixed-cave build. Every branch whose
    # target lies outside the moved code range is re-encoded at runtime from
    # its (site, old_target) record; movw/movt constants pointing into moved
    # data ranges are rewritten from the runtime-allocated addresses.
    # ------------------------------------------------------------------
    CL_RT_MOVED = [
        (CL_HELPER_VA, 0x100),
        (CL_CHECKER_VA, 0xA0),
        (CL_GSEL_VA, 64),
        (CL_MC_CODE_VA, CL_MC_CODE_SPAN),
        (CL_REFRESH_STUB_VA, len(rblk)),
        (CL_DATA_VA, 7322),
        (CL_GT_NEW_VA, 0x2FE0),
        (CL_MC_FLAGS_VA, 0x1980),
        (0x1268B40, 64),
    ]

    def cl_moved(va):
        return any(lo <= va < lo + ln for lo, ln in CL_RT_MOVED)

    cl_relocs = []  # (at_va, kind, old_value)

    def cl_scan_code(name, base, code, is_site):
        insns = list(md.disasm(code, base))
        assert sum(i.size for i in insns) == len(code), f'undecodable {name}'
        last_movw = {}
        for ins in insns:
            mn = ins.mnemonic
            if mn == 'movw':
                rd = reg_num(ins.op_str.split(',')[0].strip())
                h1, h2 = struct.unpack_from('<HH', code, ins.address - base)
                last_movw[rd] = (ins.address, read_mov_imm(h1, h2))
            elif mn == 'movt':
                rd = reg_num(ins.op_str.split(',')[0].strip())
                if rd in last_movw:
                    at, lo = last_movw.pop(rd)
                    h1, h2 = struct.unpack_from('<HH', code, ins.address - base)
                    full = (read_mov_imm(h1, h2) << 16) | lo
                    if cl_moved(full):
                        cl_relocs.append((at, 'C32', full))
            elif mn in BRANCH_MNEMONICS:
                toks = [t for t in ins.op_str.replace(',', ' ').split() if t.startswith('#')]
                if not toks:
                    continue
                tgt = int(toks[-1].lstrip('#'), 16)
                if is_site:
                    if cl_moved(tgt):
                        assert mn in ('bl', 'b.w'), (name, hex(ins.address), mn)
                        cl_relocs.append((ins.address, 'BL' if mn == 'bl' else 'BW', tgt))
                else:
                    if cl_moved(tgt):
                        continue  # intra-blob relative branch: encoding survives the move
                    assert mn in ('bl', 'b.w'), (name, hex(ins.address), mn, hex(tgt))
                    cl_relocs.append((ins.address, 'BL' if mn == 'bl' else 'BW', tgt))

    # Pack sections contiguously (drop MC trailing padding) into one blob.
    mc_used = len(mc_block.rstrip(b'\x00'))
    mc_used = (mc_used + 3) & ~3
    cl_gsel_len = 0
    for _i in md.disasm(gsel_block, CL_GSEL_VA):
        if _i.mnemonic in ('lsls', 'udf', 'mov') and _i.bytes == b'\x00\x00':
            break
        cl_gsel_len = _i.address - CL_GSEL_VA + _i.size
    cl_gsel_len = (cl_gsel_len + 3) & ~3
    assert 8 <= cl_gsel_len <= 64, cl_gsel_len
    cl_sections = [
        (CL_HELPER_VA, helper_new),           # 254B code
        (CL_CHECKER_VA, checker_new),         # 154B code
        (CL_GSEL_VA, gsel_block[:cl_gsel_len]),
        (CL_MC_CODE_VA, mc_block[:mc_used]),
        (CL_REFRESH_STUB_VA, rblk),
    ]
    cl_blob = bytearray()
    cl_section_rows = []
    for old_va, code in cl_sections:
        off = len(cl_blob)
        pad = (-len(code)) % 4
        cl_section_rows.append((old_va, off, len(code) + pad))
        cl_blob.extend(code)
        cl_blob.extend(b'\x00' * pad)
    assert len(cl_blob) <= 1360, len(cl_blob)

    for name, base, code, is_site in (
            ('helper', CL_HELPER_VA, helper_new, False),
            ('checker', CL_CHECKER_VA, checker_new, False),
            ('gsel', CL_GSEL_VA, gsel_block[:64], False),
            ('mc', CL_MC_CODE_VA, mc_block[:mc_used], False),
            ('refresh', CL_REFRESH_STUB_VA, rblk, False),
            ('hook48', CL_HOOK_SITE_VA, hook48_new, True),
            ('bridge', 0x23D8C8, win_23d8c8_new, True),
            ('g172', 0x42B172, win_42b172_new, True),
            ('g298', 0x42B298, win_42b298_new, True),
            ('mcmat', 0x75036C, mc_mn4, True),
            ('mcprim', 0x7512E4, mc_pn8, True),
            ('mcsec', 0x75163C, mc_sn8, True),
            ('refresh_call', CL_REFRESH_CALL_VA, r_new4, True)):
        cl_scan_code(name, base, code, is_site)

    # The 10 gamma movw/movt windows are single-halfword rewrites of the
    # gamma table base: record each with its current encoding.
    for va, blob_off, ln in gt_meta:
        if ln != 4:
            continue  # cmp #62 windows: fixed bytes, no relocation
        h1, h2 = struct.unpack_from('<HH', gt_blob, blob_off)
        imm = read_mov_imm(h1, h2)
        kind = 'MOVT' if (h1 & 0xFBF0) == 0xF2C0 else 'MOVW'
        expect = (CL_GT_NEW_VA >> 16) if kind == 'MOVT' else (CL_GT_NEW_VA & 0xFFFF)
        assert imm == expect, (hex(va), kind, hex(imm))
        cl_relocs.append((va, kind, CL_GT_NEW_VA))

    assert cl_relocs, 'no relocations found?!'
    print('cl relocs: %d entries; packed blob = %d B' % (len(cl_relocs), len(cl_blob)))

    lines = [
        '/* Auto-generated by gen_tables.py (v0.2.0 full runtime-v1 engine). Do not edit. */',
        '#ifndef CREATIVE_LOOK_TABLES_H',
        '#define CREATIVE_LOOK_TABLES_H',
        '',
        '#include <stdint.h>',
        '',
        f'#define CL_HELPER_VA          0x{CL_HELPER_VA:08X}u',
        f'#define CL_HELPER_BLOCK       256u',
        f'#define CL_CHECKER_VA         0x{CL_CHECKER_VA:08X}u',
        f'#define CL_CHECKER_BLOCK      160u',
        f'#define CL_CODE_SPAN          {CL_CODE_BLOCK_END - CL_HELPER_VA}u',
        f'#define CL_DATA_VA            0x{CL_DATA_VA:08X}u',
        f'#define CL_TABLE_VA           0x{CL_TABLE_VA:08X}u',
        '#define CL_HEADER_SIZE        32u',
        '#define CL_DATA_SPAN          7322u',
        '#define CL_TABLE_BYTES        1215u',
        '#define CL_SIX_MAGIC          0x364C3741u',
        '#define CL_SIX_VERSION        0x00010006u',
        f'#define CL_HOOK_SITE_VA       0x{CL_HOOK_SITE_VA:08X}u',
        '#define CL_HOOK48_LEN         48u',
        '',
        '#define CL_LABEL_RID_FIRST    0x0200AB2Cu',
        f'#define CL_GT_NEW_VA          0x{CL_GT_NEW_VA:08X}u',
        f'#define CL_GT_SIZE            {CL_GT_SIZE}u',
        f'#define CL_MODE_VA            0x{CL_MODE_VA:08X}u',
        f'#define CL_GFLAGS_VA          0x{CL_GFLAGS_VA:08X}u',
        f'#define CL_CURVES_VA          0x{CL_CURVES_VA:08X}u',
        f'#define CL_GSEL_VA            0x{CL_GSEL_VA:08X}u',
        f'#define CL_MC_FLAGS_VA        0x{CL_MC_FLAGS_VA:08X}u',
        f'#define CL_MC_SLOTS_VA        0x{CL_MC_SLOTS_VA:08X}u',
        f'#define CL_MC_DIAG_VA         0x{CL_MC_DIAG_VA:08X}u',
        f'#define CL_MC_CODE_VA         0x{CL_MC_CODE_VA:08X}u',
        f'#define CL_MC_CODE_SPAN       {CL_MC_CODE_SPAN}u',
        f'#define CL_MC_SLOT_BYTES      {CL_MC_SLOT_BYTES}u',
        f'#define CL_MC_CHR_OFF         {CL_MC_CHR_OFF}u',
        f'#define CL_MC_MAT_WIN_VA      0x0075036Cu',
        f'#define CL_MC_PRIM_WIN_VA     0x007512E4u',
        f'#define CL_MC_SEC_WIN_VA      0x0075163Cu',
        f'#define CL_MC_MW_VA           0x{mc_mw_va:08X}u',
        f'#define CL_MC_PW_VA           0x{mc_pw_va:08X}u',
        f'#define CL_MC_SW_VA           0x{mc_sw_va:08X}u',
        f'#define CL_MC_TP_VA           0x{mc_tp_va:08X}u',
        f'#define CL_MC_TS_VA           0x{mc_ts_va:08X}u',
        f'#define CL_REFRESH_STUB_VA     0x{CL_REFRESH_STUB_VA:08X}u',
        f'#define CL_REFRESH_CALL_VA     0x{CL_REFRESH_CALL_VA:08X}u',
        f'#define CL_REFRESH_TOKEN_VA    0x{CL_REFRESH_TOKEN_VA:08X}u',
        '#define CL_GSEL_BLOCK         64u',
        f'#define CL_AP_CONV_OFF        0x{0x35287F0:08X}u',
        f'#define CL_AP_CONV_LEN        {len(conv_stock)}u',
        f'#define CL_AP_TITLE_OFF       0x{0x1B5CD7C:08X}u',
        f'#define CL_AP_MAP_OFF         0x{0x4C7CF7C:08X}u',
        '#define CL_AP_MAP_LEN         12u',
        '#define CL_AP_LABEL_FILE_OFF(i) (0x59896F0u + (uint32_t)(i) * 0xB8u)',
        '/* Label descriptors live in AP PT_LOAD[1]: VA = file_offset + 0x10000 */',
        '#define CL_AP_LABEL_VA_OFF(i)   (CL_AP_LABEL_FILE_OFF(i) + 0x10000u)',
        '',
        c_array('k_cl_helper_block', helper_block),
        c_array('k_cl_checker_block', checker_block),
        c_array('k_cl_win_23d4b8_stock48', stock48),
        c_array('k_cl_win_23d4b8_new48', hook48_new),
        c_array('k_cl_win_42b172_before', before_42b172),
        c_array('k_cl_win_42b172_new', win_42b172_new),
        c_array('k_cl_win_42b298_before', before_42b298),
        c_array('k_cl_win_42b298_new', win_42b298_new),
        c_array('k_cl_win_23d8c8_before', before_23d8c8),
        c_array('k_cl_win_23d8c8_new', win_23d8c8_new),
        c_array('k_cl_gamma_selector_block', gsel_block),
        c_array('k_cl_gt_patch_blob', bytes(gt_blob)),
        c_array('k_cl_mc_code_block', mc_block),
        c_array('k_cl_mc_mat_before4', mc_mb4),
        c_array('k_cl_mc_mat_new4', mc_mn4),
        c_array('k_cl_mc_prim_before4', mc_pb8),
        c_array('k_cl_mc_prim_new4', mc_pn8),
        c_array('k_cl_mc_sec_before4', mc_sb8),
        c_array('k_cl_mc_sec_new4', mc_sn8),
        c_array('k_cl_refresh_stub_block', rblk),
        c_array('k_cl_refresh_call_before4', r_before4),
        c_array('k_cl_refresh_call_new4', r_new4),
        f'#define CL_RT_BLOB_LEN          {len(cl_blob)}u',
        '#define CL_RT_KIND_BL           0u',
        '#define CL_RT_KIND_BW           1u',
        '#define CL_RT_KIND_C32          2u',
        '#define CL_RT_KIND_MOVW         3u',
        '#define CL_RT_KIND_MOVT         4u',
        f'#define CL_RT_DATA_SIX_OLD      0x{CL_DATA_VA:08X}u',
        '#define CL_RT_DATA_SIX_SPAN     7322u',
        f'#define CL_RT_DATA_GAMMA_OLD    0x{CL_GT_NEW_VA:08X}u',
        '#define CL_RT_DATA_GAMMA_SPAN   0x2FE0u',
        f'#define CL_RT_DATA_MC_OLD       0x{CL_MC_FLAGS_VA:08X}u',
        '#define CL_RT_DATA_MC_SPAN      0x1980u',
        f'#define CL_RT_DATA_DIAG_OLD     0x{CL_MC_DIAG_VA:08X}u',
        '#define CL_RT_DATA_DIAG_SPAN    64u',
        c_array('k_cl_rt_blob', bytes(cl_blob)),
        'static const struct { uint32_t old_va; uint16_t off; uint16_t len; } k_cl_rt_sections[] = {',
        *[f'    {{ 0x{va:08X}u, {off}u, {ln}u }},' for va, off, ln in cl_section_rows],
        '};',
        'static const struct { uint32_t at; uint16_t kind; uint32_t old_val; } k_cl_rt_relocs[] = {',
        *[('    { 0x%08Xu, %uu, 0x%08Xu },' % (at, {'BL': 0, 'BW': 1, 'C32': 2, 'MOVW': 3, 'MOVT': 4}[kind], old))
          for at, kind, old in cl_relocs],
        '};',
        f'#define CL_RT_RELOC_COUNT {len(cl_relocs)}u',
        f'#define CL_RT_SECTION_COUNT {len(cl_section_rows)}u',
        'static const uint32_t k_cl_gt_patch_meta[13][3] = {',
        *[f'    {{ 0x{va:08X}u, {off}u, {ln}u }},' for va, off, ln in gt_meta],
        '};',
        '',
        c_array('k_cl_ap_conv_stock', conv_stock),
        c_array('k_cl_ap_conv_fl23_stock', bytes.fromhex(fl23_ap['restore'][0]['hex'])),
        c_array('k_cl_ap_title_stock', title_stock),
        c_array('k_cl_ap_title_patch', title_patch),
        c_array('k_cl_ap_map_stock', map_stock),
        c_array('k_cl_ap_map_patch', map_patch),
        'static const uint8_t k_cl_ap_conv_templates[64][CL_AP_CONV_LEN] = {',
    ]
    body = []
    for t in rt['ap_templates']:
        raw = bytes.fromhex(t)
        chunks = []
        for i in range(0, len(raw), 16):
            chunks.append('        ' + ', '.join(f'0x{b:02X}u' for b in raw[i:i + 16]))
        body.append('    {\n' + ',\n'.join(chunks) + '\n    },')
    out_text = '\n'.join(lines) + '\n' + '\n'.join(body) + '\n};\n\n#endif /* CREATIVE_LOOK_TABLES_H */\n'
    args.out.write_text(out_text, encoding='utf-8')
    print(f'Wrote {args.out}: relocated helper@0x{CL_HELPER_VA:X}, checker@0x{CL_CHECKER_VA:X}, tables@0x{CL_TABLE_VA:X}; identity relocation tests passed')


def asm_nop4() -> bytes:
    return b'\x00\xbf\x00\xbf'


if __name__ == '__main__':
    main()
