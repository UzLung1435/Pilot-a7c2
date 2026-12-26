#!/usr/bin/env python3
"""Port the A7C II Pilot DT_INIT startup hook to the ILCE-A7C2 4.39 (broom) appFw.so.

The 4.39 image is a modified 2.01 body: it appends its own init code in the
former PT_LOAD[0] tail (including sub_51A6DE0 which dlopens
/usr/lib/a7c2-tools/precapture/binding.so), moves the program header table to
file offset 0x5F70000, adds two PT_LOAD segments and repoints DT_INIT to
0x98E0098. The original .init (0x165CFB8..0x165CFCC) is unchanged and is still
called by sub_51A6DE0, so the Pilot hook site is still 0x165CFC4. Only the
island has to move: 0x51A6D00 is now broom code, so use the free gap right
after PT_LOAD[0] p_filesz (0x51AC558), which is all zero up to PT_LOAD[1].

Only 5 AArch64 branches are re-encoded (4 external + hook); every other
PC-relative byte of the 1280 B island is copied verbatim, including the five
inline a7c2 identity strings. Model identity (models.json / a7c2) is reused.
"""
from __future__ import annotations

import hashlib
import importlib.util
import json
import struct
import sys
from pathlib import Path

from capstone import Cs, CS_ARCH_ARM64, CS_MODE_LITTLE_ENDIAN

ROOT = Path(r"D:\Code\Sony_Cam_Compare")
PILOT = ROOT / "Pilot"
sys.path.insert(0, str(PILOT))
from tools.pilot_tool import models as pilot_models  # noqa: E402
from tools.pilot_tool.spec import patch_image, validate_spec  # noqa: E402

BASELINE = ROOT / "work" / "a7c2-439-unpack" / "appFw.so"
REF_SPEC = PILOT / "patch.a7c2.image.json"
REF_MAP = PILOT / "patch.a7c2.json"
FW439_CP = PILOT / "patch.a7c2-fw439.cp.json"
OUT_SPEC = PILOT / "patch.a7c2-fw439.image.json"
OUT_MAP = PILOT / "patch.a7c2-fw439.json"
OUT_DIR = ROOT / "work" / "a7c2-439-unpack" / "out"
OUT_IMAGE = OUT_DIR / "appFw.a7c2-fw439.pilot.so"
OUT_VERIFY = OUT_DIR / "ap_fw439_verification.json"

BASELINE_SHA = "4ee828407229197b00e30fbb6b0196a50bb8fe1a31dd64f3c12005fa9797daec"
ISLAND_SIZE = 0x500
HOOK = 0x165CFC4
ISLAND_OLD = 0x51A6D00
ISLAND_NEW = 0x51AC558
PH0_FIELDSZ = 0x5F70020
PH0_FIELDMEM = 0x5F70028
PH1_OFFSET = 0x51B7718
DLSYM_PLT = 0x165E810
DLOPEN_PLT = 0x165E490
RETURN = HOOK + 4
BROOM_INIT = 0x51A6DE0
BROOM_DSO = "/usr/lib/a7c2-tools/precapture/binding.so"


def sha(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def u64(d, o):
    return struct.unpack_from("<Q", d, o)[0]


def encode_branch(at: int, target: int, link: bool) -> bytes:
    delta = target - at
    if delta % 4 or not -(1 << 27) <= delta < (1 << 27):
        raise ValueError(f"branch out of range: {at:#x} -> {target:#x}")
    imm = (delta >> 2) & 0x03FFFFFF
    return struct.pack("<I", (0x94000000 if link else 0x14000000) | imm)


def main() -> int:
    cfg = pilot_models.load_models()["models"]["a7c2"]
    slots = pilot_models.load_models()["island_string_slots"]
    header_check = pilot_models.verify_c_header()

    ref_spec = json.loads(REF_SPEC.read_text(encoding="utf-8-sig"))
    ref_island = bytes.fromhex(next(p for p in ref_spec["patches"]
                                   if p["id"] == "post_fsys_mount_dlopen_island")["after"])
    assert len(ref_island) == ISLAND_SIZE

    data = BASELINE.read_bytes()
    assert len(data) == 100207368 and sha(data) == BASELINE_SHA
    assert data[HOOK:HOOK + 4] == bytes.fromhex("fd7bc1a8")
    assert data[HOOK + 4:HOOK + 8] == bytes.fromhex("c0035fd6")
    assert data[0x165CFB8:0x165CFB8 + 0x14].hex() == \
        "fd7bbfa9fd03009101c90494fd7bc1a8c0035fd6"
    assert u64(data, PH0_FIELDSZ) == u64(data, PH0_FIELDMEM) == ISLAND_NEW
    assert u64(data, 0x20) == 0x5F70000, "unexpected e_phoff"
    new_size = ISLAND_NEW + ISLAND_SIZE
    assert new_size == 0x51ACA58 <= PH1_OFFSET
    assert set(data[ISLAND_NEW:new_size]) == {0}, "island gap not empty"
    assert set(data[ISLAND_OLD:ISLAND_OLD + ISLAND_SIZE]) != {0}, "broom init code missing"
    assert BROOM_DSO.encode() in data

    # Re-encode only external PC-relative branches; island-local ones keep their
    # displacement, and ADR-referenced string slots need no change.
    md = Cs(CS_ARCH_ARM64, CS_MODE_LITTLE_ENDIAN)
    island = bytearray(ref_island)
    relocations = []
    for ins in md.disasm(ref_island, ISLAND_OLD):
        if ins.mnemonic not in ("bl", "b") or not ins.op_str.startswith("#"):
            continue
        target = int(ins.op_str[1:], 0)
        if ISLAND_OLD <= target < ISLAND_OLD + ISLAND_SIZE:
            continue
        if target not in (DLSYM_PLT, DLOPEN_PLT, RETURN):
            raise ValueError(f"unmapped external branch at +{ins.address - ISLAND_OLD:#x}: {target:#x}")
        src = ins.address - ISLAND_OLD
        word = encode_branch(ISLAND_NEW + src, target, ins.mnemonic == "bl")
        island[src:src + 4] = word
        relocations.append(dict(offset=hex(src), instruction=ins.mnemonic,
                                target=hex(target), bytes=word.hex()))
    assert len(relocations) == 4, relocations
    island = bytes(island)
    hook_word = encode_branch(HOOK, ISLAND_NEW, False)
    size_old = struct.pack("<Q", ISLAND_NEW)
    size_new = struct.pack("<Q", new_size)

    windows = [
        dict(id="post_fsys_mount_branch", offset=hex(HOOK),
             before="fd7bc1a8", after=hook_word.hex()),
        dict(id="post_fsys_mount_dlopen_island", offset=hex(ISLAND_NEW),
             before=bytes(ISLAND_SIZE).hex(), after=island.hex()),
        dict(id="pt_load0_p_filesz", offset=hex(PH0_FIELDSZ),
             before=size_old.hex(), after=size_new.hex()),
        dict(id="pt_load0_p_memsz", offset=hex(PH0_FIELDMEM),
             before=size_old.hex(), after=size_new.hex()),
    ]
    patched = bytearray(data)
    for w in windows:
        off = int(w["offset"], 16)
        val = bytes.fromhex(w["after"])
        assert patched[off:off + len(val)] == bytes.fromhex(w["before"])
        patched[off:off + len(val)] = val
    patched = bytes(patched)
    patched_sha = sha(patched)

    spec = {
        "schema": "pilot.patch.v1",
        "id": "a7c2-439-broom-pilot-startup",
        "kind": "file",
        "target": {"model": "Sony ILCE-7CM2 (A7C II)",
                   "firmware": "4.39 (broom / precapture)",
                   "component": "appFw.so",
                   "sha256": BASELINE_SHA, "patched_sha256": patched_sha,
                   "size_bytes": len(data)},
        "patches": [dict(id=w["id"], offset=w["offset"],
                         before=w["before"], after=w["after"]) for w in windows],
    }
    validate_spec(spec)
    assert patch_image(spec, data) == patched
    assert patch_image(spec, patched, restore=True) == data

    # Only the four declared windows may differ.
    diff = [i for i, (a, b) in enumerate(zip(data, patched)) if a != b]
    allowed = set()
    for w in windows:
        allowed.update(range(int(w["offset"], 16), int(w["offset"], 16) + len(bytes.fromhex(w["after"]))))
    assert set(diff) <= allowed and len(diff) <= sum(len(bytes.fromhex(w["after"])) for w in windows)

    check = {"hook": None, "external_branches": [], "replayed_ldp": False, "strings": []}
    for ins in md.disasm(patched[HOOK:HOOK + 4], HOOK):
        check["hook"] = f"{ins.mnemonic} {ins.op_str}"
    for ins in md.disasm(patched[ISLAND_NEW:new_size], ISLAND_NEW):
        if ins.mnemonic in ("bl", "b") and ins.op_str.startswith("#"):
            t = int(ins.op_str[1:], 0)
            if not ISLAND_NEW <= t < new_size:
                check["external_branches"].append(dict(at=hex(ins.address),
                                                      instruction=ins.mnemonic, target=hex(t)))
        if ins.bytes == bytes.fromhex("fd7bc1a8"):
            check["replayed_ldp"] = True
    for slot, text in cfg["island_strings"].items():
        off = int(slot, 16)
        enc = text.encode("ascii")
        assert patched[ISLAND_NEW + off:ISLAND_NEW + off + len(enc) + 1] == enc + b"\0"
        check["strings"].append(dict(slot=slot, text=text, offset=hex(ISLAND_NEW + off)))
    assert check["replayed_ldp"] and len(check["external_branches"]) == 4
    assert {int(b["target"], 16) for b in check["external_branches"]} == \
        {DLSYM_PLT, DLOPEN_PLT, RETURN}
    assert check["hook"] == f"b #{ISLAND_NEW:#x}"
    assert u64(patched, PH0_FIELDSZ) == u64(patched, PH0_FIELDMEM) == new_size
    assert patched[BROOM_INIT:BROOM_INIT + 0x28] == data[BROOM_INIT:BROOM_INIT + 0x28]

    ref_map = json.loads(REF_MAP.read_text(encoding="utf-8-sig"))
    runtime = dict(ref_map["runtime"])
    analysis = dict(ref_map["analysis"])
    analysis.update({
        "source_baseline": str(BASELINE).replace("\\", "/"),
        "dt_init_va": "0x98e0098",
        "dt_init_note": ("4.39 broom repoints DT_INIT to .init_proc 0x98E0098 in the new "
                         "PT_LOAD[6]; .init_proc calls sub_51A6DE0, which calls the original "
                         ".init 0x165CFB8 and then dlopens " + BROOM_DSO),
        "hook_site_va": hex(HOOK),
        "init_bytes": data[0x165CFB8:0x165CFB8 + 0x14].hex(),
        "island_relocations": relocations,
        "broom_coexistence": ("Island moved from 0x51A6D00 (now broom code) to 0x51AC558; "
                               "the broom init/dlsym chain is untouched and keeps running "
                               "after the island replays the .init epilogue and returns."),
        "model_isolation": dict(analysis["model_isolation"], c_header_sync=header_check),
    })
    analysis["loader_calls"] = dict(analysis["loader_calls"],
                                    dlsym_plt=hex(DLSYM_PLT), dlopen_plt=hex(DLOPEN_PLT),
                                    dlsym_got_file_offset="0x5bc1c10",
                                    dlopen_got_file_offset="0x5bc1a50")
    patch_map = {
        "schema": "pilot.patch-map.v1",
        "title": "A7C II 4.39 (broom) DT_INIT Pilot startup hook",
        "purpose": ("Load the a7c2 Pilot bootstrap at the original .init return without "
                    "disturbing the broom precapture init chain."),
        "target": {"model": cfg["camera"], "firmware": "4.39 (broom / precapture)",
                   "binary_size": len(data), "binary_sha256": BASELINE_SHA,
                   "patched_binary_sha256": patched_sha,
                   "coordinate_rule": ("PT_LOAD[0] and PT_LOAD[1] have VA == file offset "
                                       "(rw_delta=0 on 4.39, unlike 2.01's +0x10000). "
                                       "PT_LOAD[6]/[7] use VA = file offset + 0x9360000. "
                                       "The program header table lives at file 0x5F70000."),
                   "model_identity_note": ("runtime.firmware stays 2.01 because models.json is "
                                            "the single source of the a7c2 model identity; "
                                            "4.39 broom is a different baseline of the same body, "
                                            "so a7c2 DSO names, markers and module tags are reused.")},
        "runtime": runtime,
        "analysis": analysis,
        "segment": {"program_header_index": 0,
                    "program_header_offset": "0x5f70000",
                    "p_filesz_field_offset": hex(PH0_FIELDSZ),
                    "p_memsz_field_offset": hex(PH0_FIELDMEM),
                    "original_size": hex(ISLAND_NEW), "target_size": hex(new_size),
                    "next_load_file_offset": hex(PH1_OFFSET),
                    "overlap_after_extension": False,
                    "island_va": hex(ISLAND_NEW), "island_size": hex(ISLAND_SIZE),
                    "alignment_note": ("PT_LOAD[0] ends already 8-aligned at 0x51AC558; "
                                       "0xB1C0 bytes of zero padding precede PT_LOAD[1]. "
                                       "The 2.01 island at 0x51A6D00 is broom code on 4.39.")},
        "patches": [dict(id=w["id"], kind="AArch64 B immediate" if w["id"] == "post_fsys_mount_branch"
                         else ("ELF64 program-header field" if "pt_load" in w["id"]
                               else "AArch64 code and inline strings"),
                         va=w["offset"], file_offset=w["offset"],
                         length=len(bytes.fromhex(w["after"])),
                         original_bytes=w["before"], target_bytes=w["after"])
                    for w in windows],
        "preconditions": [
            f"Input must be the 4.39 broom appFw.so with SHA-256 {BASELINE_SHA}.",
            "The .init hook instruction, the island gap and both PT_LOAD[0] size fields must match their recorded values.",
            f"The broom init chain ({BROOM_DSO}) must remain intact; the island must not be placed at 0x51A6D00.",
            f"{cfg['dso_soname']} must be staged at {cfg['dso_path']} and export the a7c2 marker/callback/get_api symbols.",
            f"SD modules must still export {cfg['module_model_symbol']}; model isolation is shared with the 2.01 a7c2 build.",
            "Offline structural description only: installation needs a matching AP writer, DSO hashes and USB transport, and has NOT been validated on a body.",
        ],
        "cp": json.loads(FW439_CP.read_text(encoding="utf-8-sig"))["cp"],
    }

    OUT_DIR.mkdir(parents=True, exist_ok=True)
    OUT_SPEC.write_text(json.dumps(spec, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    OUT_MAP.write_text(json.dumps(patch_map, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    OUT_IMAGE.write_bytes(patched)
    OUT_VERIFY.write_text(json.dumps({
        "baseline": {"path": str(BASELINE).replace("\\", "/"), "size": len(data),
                     "sha256": BASELINE_SHA},
        "patched": {"path": str(OUT_IMAGE).replace("\\", "/"), "size": len(patched),
                    "sha256": patched_sha},
        "elf": {"dt_init": "0x98e0098", "original_init": "0x165cfb8", "hook": hex(HOOK),
                "island": hex(ISLAND_NEW), "island_size": hex(ISLAND_SIZE),
                "new_p_filesz": hex(new_size), "p_filesz_field": hex(PH0_FIELDSZ),
                "phdr_table_offset": "0x5f70000", "rw_delta": "0x0",
                "dlsym_plt": hex(DLSYM_PLT), "dlopen_plt": hex(DLOPEN_PLT),
                "broom_init": hex(BROOM_INIT), "broom_dso": BROOM_DSO},
        "island_branch_relocations": relocations,
        "model_isolation": {"model": "a7c2", "c_header_sync": header_check,
                            "reused_identity": True},
        "post_patch_disassembly": check,
        "spec_roundtrip": {"apply_ok": True, "restore_ok": True},
        "changed_bytes": len(diff),
    }, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")

    print("A7C II 4.39 broom AP patch built and verified offline")
    print(f"  baseline : {BASELINE_SHA} ({len(data):,} B)")
    print(f"  patched  : {patched_sha} ({len(patched):,} B)")
    print(f"  hook     : {HOOK:#x} -> island {ISLAND_NEW:#x} ({check['hook']})")
    print(f"  PT_LOAD0 : {ISLAND_NEW:#x} -> {new_size:#x} @0x{PH0_FIELDSZ:x}/0x{PH0_FIELDMEM:x}")
    print(f"  external branches: {[b['target'] for b in check['external_branches']]}")
    print(f"  broom init preserved: {BROOM_INIT:#x}, {BROOM_DSO}")
    print(f"  outputs  : {OUT_SPEC.name}, {OUT_MAP.name}, {OUT_IMAGE.name}, {OUT_VERIFY.name}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
