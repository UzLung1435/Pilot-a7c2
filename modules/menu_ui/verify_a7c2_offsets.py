#!/usr/bin/env python3
"""Read-only, reproducible verification of the A7C II Menu UI point manifest.

Unlike the v1 verifier (which only checked that code addresses were inside an
executable PT_LOAD), this one replays every value the re-ported backend
preflights at runtime: GOT slots, factory slots, the two 12-item layout
arrays, the widget name table, the menu/page tables, key records and the
view_string::draw prologue.

    python3 verify_a7c2_offsets.py <appFw.so> [--manifest a7c2_offsets.json]

Exit 0 = every point matches; 1 = at least one mismatch (details printed).
The script never writes to the image.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import struct
import sys
from pathlib import Path


def elf_loads(data: bytes):
    if data[:4] != b"\x7fELF" or data[4:6] != b"\x02\x01":
        raise ValueError("not an ELF64 little-endian image")
    phoff = struct.unpack_from("<Q", data, 0x20)[0]
    phentsize, phnum = struct.unpack_from("<HH", data, 0x36)
    loads = []
    for index in range(phnum):
        off = phoff + index * phentsize
        p_type, flags = struct.unpack_from("<II", data, off)
        p_offset, p_vaddr, _, p_filesz, p_memsz = struct.unpack_from(
            "<QQQQQ", data, off + 8
        )
        if p_type == 1:
            loads.append(dict(index=index, flags=flags, off=p_offset,
                              va=p_vaddr, filesz=p_filesz, memsz=p_memsz))
    return loads


class Image:
    def __init__(self, path: Path):
        self.data = path.read_bytes()
        self.loads = elf_loads(self.data)
        self.size = len(self.data)

    def file_offset(self, va: int):
        for seg in self.loads:
            if seg["va"] <= va < seg["va"] + seg["filesz"]:
                return seg["off"] + va - seg["va"]
        return None

    def in_memory(self, va: int):
        return any(seg["va"] <= va < seg["va"] + seg["memsz"]
                   for seg in self.loads)

    def read(self, va: int, size: int):
        off = self.file_offset(va)
        if off is None:
            raise ValueError(f"VA 0x{va:x} is not file-backed")
        return self.data[off:off + size]

    def u32(self, va: int):
        return struct.unpack("<I", self.read(va, 4))[0]

    def u64(self, va: int):
        return struct.unpack("<Q", self.read(va, 8))[0]


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("image", type=Path)
    parser.add_argument("--manifest", type=Path,
                        default=Path(__file__).with_name("a7c2_offsets.json"))
    parser.add_argument("--quiet", action="store_true")
    args = parser.parse_args()

    manifest = json.loads(args.manifest.read_text(encoding="utf-8"))
    image = Image(args.image)
    errors: list[str] = []
    checks = 0

    def check(condition: bool, label: str, detail: str = ""):
        nonlocal checks
        checks += 1
        if not condition:
            errors.append(f"{label}: {detail}" if detail else label)

    def h(value: str) -> int:
        return int(value, 0)

    digest = hashlib.sha256(image.data).hexdigest()
    target = manifest["target"]
    check(image.size == target["appfw_size"], "image size",
          f"0x{image.size:x} != 0x{target['appfw_size']:x}")
    check(digest in target["accepted_appfw_sha256"], "sha256", digest)
    if not args.quiet:
        print(f"image  : {args.image}")
        print(f"sha256 : {digest}")
        print(f"loads  : " + ", ".join(
            f"[{s['index']}] va=0x{s['va']:x} off=0x{s['off']:x} "
            f"filesz=0x{s['filesz']:x}" for s in image.loads))

    # --- GOT / pointer slots -------------------------------------------
    for name, spec in manifest["got_slots"].items():
        slot, expected = h(spec["slot"]), h(spec["value"])
        got = image.u64(slot)
        check(got == expected, f"GOT {name}",
              f"0x{slot:x} -> 0x{got:x}, expected 0x{expected:x}")

    ss = manifest["set_string_got"]
    for key in ("rid", "cstr"):
        got = image.u64(h(ss[key]))
        check(got == h(ss["static_value"]), f"setString GOT {key}",
              f"0x{got:x} != {ss['static_value']}")

    for name, spec in manifest["factory_slots"].items():
        if "slot" not in spec:
            continue
        slot, expected = h(spec["slot"]), h(spec["value"])
        got = image.u64(slot)
        check(got == expected, f"factory {name}",
              f"0x{slot:x} -> 0x{got:x}, expected 0x{expected:x}")
        if "sid" in spec:
            sid = image.u32(slot + h(manifest["page_table"]["sid_offset"]))
            check(sid == h(spec["sid"]), f"factory {name} sid",
                  f"0x{sid:x} != {spec['sid']}")

    # --- layout arrays (the overturned claim) --------------------------
    la = manifest["layout_arrays"]
    stride, count = h(la["item_size"]), la["item_count"]
    for key in ("a", "b"):
        base = h(la[key])
        buf = image.read(base, stride * count)
        for i in range(count):
            item = buf[i * stride:(i + 1) * stride]
            m1 = struct.unpack_from("<I", item, h(la["marker1_offset"]))[0]
            m2 = struct.unpack_from("<I", item, h(la["marker2_offset"]))[0]
            check(m1 == h(la["marker1"]) and m2 == h(la["marker2"]),
                  f"layout {key} item {i}", f"markers 0x{m1:x}/0x{m2:x}")
    name_table = h(la["name_table"])
    offsets = [image.u32(name_table + 4 * i)
               for i in range(len(la["name_offsets"]))]
    check(offsets == [h(x) for x in la["name_offsets"]], "name table offsets",
          str([hex(x) for x in offsets]))

    # --- menu / page tables --------------------------------------------
    mt = manifest["menu_table"]
    base = h(mt["base"])
    check(image.u32(base) == mt["category_count"], "menu category count",
          str(image.u32(base)))
    cat0 = base + h(mt["category_base_offset"])
    check(image.u32(cat0 + h(mt["group_count_offset"])) == 1,
          "menu cat0 group count",
          str(image.u32(cat0 + h(mt["group_count_offset"]))))
    slot = image.read(base + h(mt["pilot_slot_offset"]), h(mt["group_stride"]))
    check(not any(slot), "menu pilot slot empty",
          f"first non-zero at byte {next((i for i, b in enumerate(slot) if b), -1)}")

    pt = manifest["page_table"]
    check(image.u32(h(pt["base"]) + 0x20) == 0, "page table entry 0 sid")
    for sid, addr in (("0x2CB", "0x5208430"), ("0x2CA", "0x52083D0")):
        check(image.u32(h(addr) + h(pt["sid_offset"])) == h(sid),
              f"page {sid} sid", hex(image.u32(h(addr) + h(pt["sid_offset"]))))

    # --- key records ----------------------------------------------------
    kr = manifest["key_records"]
    words = [image.u32(h(kr["base"]) + 4 * i)
             for i in range(len(kr["first_words"]))]
    check(words == [h(x) for x in kr["first_words"]], "key records",
          str([hex(x) for x in words]))

    # --- descriptor + view_string::draw --------------------------------
    d = manifest["descriptor"]
    check(image.u32(h(d["template"])) == h(d["label_rid"]), "descriptor label RID")
    check(image.u64(h(d["template"]) + 0x70) == h(d["visibility_fn"]),
          "descriptor visibility fn")
    vs = manifest["view_string_draw"]
    prologue = image.read(h(vs["address"]), 16).hex()
    check(prologue == vs["prologue16"], "view_string::draw prologue", prologue)

    # --- runtime caches must be .bss (no file bytes) -------------------
    for name, raw in manifest["runtime_caches"].items():
        if not isinstance(raw, str) or not raw.startswith("0x"):
            continue
        va = h(raw)
        check(image.in_memory(va), f"runtime {name} in PT_LOAD memory",
              hex(va))
        check(image.file_offset(va) is None, f"runtime {name} is .bss",
              f"0x{va:x} unexpectedly file-backed")

    if errors:
        print(f"FAIL A7C II Menu UI manifest: {len(errors)}/{checks} checks failed")
        for error in errors:
            print(f"  - {error}")
        return 1
    print(f"PASS A7C II Menu UI manifest: {checks} checks")
    print(f"status: {manifest['status']}")
    for item in manifest["overturned"]:
        print(f"overturned [{item['verdict']}]: {item['claim']}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
