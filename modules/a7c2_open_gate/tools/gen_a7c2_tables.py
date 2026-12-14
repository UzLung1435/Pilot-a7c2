#!/usr/bin/env python3
"""Generate the A7 C II 2.01 open-gate tables for the Pilot module.

The source of truth is the PC-side kit `a7cii-open-gate-test`: its
`helper/expected_*.h` headers hold the exact stock/patch bytes that the kit's
camera-side write libraries carry, already checked against the 2.01 firmware
images (see helper_c2/gen_c2_write.py there).  This script turns those headers
into compact C tables for `pilot_a7c2_open_gate.c`, copies nothing at run
time, and refuses to emit a table whose addresses the module cannot route.

    python3 tools/gen_a7c2_tables.py                # write a7c2_open_gate_tables.h
    python3 tools/gen_a7c2_tables.py --check        # verify only, write nothing
    python3 tools/gen_a7c2_tables.py --kit /path/to/a7cii-open-gate-test

Designs are fixed to the kit's default open-gate state:
  4K      3840x2560  (sensor og sq, output size 2560, encoder with MP4 headers)
  5.7K    5760x3840  (sensor og 57, four scaler units, encoder with MP4 headers)
Both take the rear screen at 3:2 (lcdfill) and the DMM write buffer (dmmwb).
NTSC and PAL differ only in the sensor design (drive mode 0x8c0 / 0x880).
"""
from __future__ import annotations

import argparse
import hashlib
import json
import re
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
MODULE_DIR = HERE.parent
DEFAULT_KIT = MODULE_DIR.parents[2] / "a7cii-open-gate-test"
DEFAULT_OUT = MODULE_DIR / "a7c2_open_gate_tables.h"

# --- addresses the module and Pilot route (patch/pilot_cp_mem.c) ------------
CP_CODE_START = 0x00128000
# Runtime A7 C II segment table: readonly-data ends here; above it is
# initialized-data and must use the /dev/pcidma data path, not UIPC code writes.
CP_CODE_END = 0x010C6B84
CP_SELF_START = 0x00C63EA4
CP_SELF_END = 0x00C64240
CP_UIPC_STATUS_VA = 0x00C64220
CP_IMAGE_RO_END = 0x01000000

AVCAM_PHYS = 0x401000000
REC_IMAGER = 0x018AEB8C
REC_CTRL_DRVPARAM = 0x684

DMM_DESIGN = "dmmwb4688_c2_v1"
LCD_DESIGN = "lcdfill_c2_v2"
OUT_DESIGN = {"4k": "outsz2560_c2_v1", "57k": "og57cp_c2_v3"}
SENSOR_DESIGN = {
    "4k": {"ntsc": "ogsq_c2_v1", "pal": "ogsq880_c2_v1"},
    "57k": {"ntsc": "og57n_c2_v1", "pal": "og57n880_c2_v1"},
}
ENC_DESIGN = {
    "4k": "ogfile2560_hs_s_c2_v2",
    "57k": "ogfile57r300m1_c2_v4",
}

TARGET_CP = 0
TARGET_LIBMPR = 1
TARGET_AVCAM = 2

# A CP site larger than this is split: the CP-side UIPC handler writes a
# message with interrupts disabled, so one 3000-byte message is far too long.
# 64 bytes matches the cache line the kit's own write libraries use.
CP_CHUNK = 64
CP_PATCH_VA = 0x00C63EA4
CP_PATCH_BIN = MODULE_DIR.parents[1] / "patch" / "cp" / "a7c2_uipc_v4" / "patch.bin"
CP_MAP = MODULE_DIR.parents[1] / "patch.a7c2.json"
CP_VA_BASE = 0x108000


def cp_windows():
    """The form-0 CP patch windows, as (id, VA, first 16 bytes).

    Current spec: `readonly-exec-flag` flips XN on the readonly-data mapping,
    `receiver-hook` branches into the cave and `uipc-v4-handler` is the handler.
    The form-1 boot-remap stub is obsolete (it was never in the final map).
    We also pin the handler's live 'PTCH' status page: a v4 probe writes the
    LE32 magic 0x50544348, so the bytes are 48 43 54 50 (not ASCII "PTCH").
    Seeing it means UIPC is really usable, not just flashed into the image."""
    d = json.loads(read_text(CP_MAP))
    cp = d.get("cp", {}).get("patch")
    if not cp or not cp.get("patches"):
        die("no cp.patch.patches in %s" % CP_MAP)
    out = []
    for p in cp["patches"]:
        after = bytes.fromhex(p["after"])
        if not after:
            die("cp window %s has no bytes" % p.get("id"))
        out.append((p.get("id", "?"), int(p["offset"]) + CP_VA_BASE, after[:16]))
    out.append(("uipc-v4-status", CP_UIPC_STATUS_VA, b"PTCH"[::-1]))
    return out


def split_cp_sites(sites):
    out = []
    for target, addr, stock, patch in sites:
        if target == TARGET_CP and len(stock) > CP_CHUNK:
            for off in range(0, len(stock), CP_CHUNK):
                out.append((target, addr + off, stock[off:off + CP_CHUNK], patch[off:off + CP_CHUNK]))
        else:
            out.append((target, addr, stock, patch))
    return out


def die(msg: str) -> "NoReturn":  # type: ignore[name-defined]
    sys.stderr.write("gen_a7c2_tables: %s\n" % msg)
    raise SystemExit(1)


def read_text(path: Path) -> str:
    try:
        return path.read_text(encoding="utf8")
    except OSError as exc:
        die("cannot read %s (%s)" % (path, exc))


def hexbytes(blob: str) -> bytes:
    return bytes(int(tok, 16) for tok in re.findall(r"0x([0-9a-fA-F]{1,2})", blob))


def section(text: str, header: str) -> str:
    start = text.find(header)
    if start < 0:
        die("missing section %r" % header)
    end = text.find("};", start)
    if end < 0:
        die("unterminated section %r" % header)
    return text[start + len(header):end]


def define_int(text: str, name: str) -> int:
    m = re.search(r"#define\s+%s\s+\(?(0x[0-9a-fA-F]+|\d+)[uU]?\b" % re.escape(name), text)
    if not m:
        die("missing #define %s" % name)
    return int(m.group(1), 0)


def check_no_overlap(items, what: str) -> None:
    """Sites of one design must not overlap: the module writes each one on its own."""
    rows = sorted(items)
    for (a_addr, a_len), (b_addr, _b_len) in zip(rows, rows[1:]):
        if a_addr + a_len > b_addr:
            die("%s: sites 0x%x+%d and 0x%x overlap" % (what, a_addr, a_len, b_addr))


def check_cp_route(addr: int, length: int, what: str) -> None:
    end = addr + length
    if addr < CP_IMAGE_RO_END:
        if addr < CP_CODE_START or end > CP_CODE_END:
            die("%s at 0x%x+%d is below 0x1000000 but outside the CP code window" % (what, addr, length))
        if end > CP_SELF_START and addr < CP_SELF_END:
            die("%s at 0x%x+%d overlaps the CP UIPC handler itself" % (what, addr, length))
    if length > 4096:
        die("%s at 0x%x is %d bytes, above Pilot's 4096-byte CP transfer limit" % (what, addr, length))


class Tables:
    def __init__(self) -> None:
        self.stock = bytearray()
        self.patch = bytearray()
        self.offs = bytearray()

    def add(self, stock: bytes, patch: bytes) -> tuple[int, int]:
        if len(stock) != len(patch):
            die("stock/patch length differ")
        so = len(self.stock)
        self.stock += stock
        po = len(self.patch)
        self.patch += patch
        return so, po

    def add_offs(self, values: list[int]) -> int:
        off = len(self.offs)
        for v in values:
            if v < 0 or v > 0xFFFF:
                die("record offset %d does not fit u16" % v)
            self.offs += v.to_bytes(2, "little")
        return off


def parse_sites_header(path: Path) -> dict:
    text = read_text(path)
    blobs = {}
    for m in re.finditer(r"static const u8 (site\d+_(?:old|new))\[\d+\] = \{([^}]*)\};", text):
        blobs[m.group(1)] = hexbytes(m.group(2))
    sites = []
    for m in re.finditer(
        r"\{\s*(0x[0-9a-fA-F]+)\s*,\s*(\d+)\s*,\s*(site\d+_old)\s*,\s*(site\d+_new)\s*,\s*(\w+)\s*,\s*(\d+)\s*\}",
        section(text, "static const struct cp_site cp_sites[] = {"),
    ):
        addr = int(m.group(1), 16)
        length = int(m.group(2))
        stock = blobs[m.group(3)]
        patch = blobs[m.group(4)]
        if int(m.group(6)) != 0:
            die("%s: cp_sites entry at 0x%x carries per-offset bytes, not supported" % (path.name, addr))
        if len(stock) != length or len(patch) != length:
            die("%s: site 0x%x length mismatch" % (path.name, addr))
        if stock == patch:
            die("%s: site 0x%x has identical stock and patch bytes" % (path.name, addr))
        check_cp_route(addr, length, "sensor site in " + path.name)
        sites.append((addr, stock, patch))

    m = re.search(r"static const unsigned short rec_offs\[(\d+)\] = \{([^}]*)\};", text)
    if not m:
        die("%s: rec_offs missing" % path.name)
    rec_offs = [int(t, 16) for t in re.findall(r"0x([0-9a-fA-F]+)", m.group(2))]
    if len(rec_offs) != int(m.group(1)):
        die("%s: rec_offs count mismatch" % path.name)
    m_stock = re.search(r"static const u8 rec_stock\[(\d+)\] = \{([^}]*)\};", text)
    m_patch = re.search(r"static const u8 rec_new\[(\d+)\] = \{([^}]*)\};", text)
    if not (m_stock and m_patch):
        die("%s: rec_stock/rec_new missing" % path.name)
    rec_stock = hexbytes(m_stock.group(2))
    rec_patch = hexbytes(m_patch.group(2))
    if not (len(rec_stock) == len(rec_patch) == len(rec_offs)):
        die("%s: record byte count mismatch" % path.name)
    if rec_stock == rec_patch:
        die("%s: record stock equals patch" % path.name)
    mode_id = define_int(text, "MODE_ID")
    rec_bytes = define_int(text, "REC_BYTES")
    if rec_bytes != len(rec_offs):
        die("%s: REC_BYTES disagrees with rec_offs" % path.name)
    return {
        "name": path.stem.replace("expected_sites_", ""),
        "path": path,
        "sites": sites,
        "record": {
            "mode_id": mode_id,
            "rec_size": 0x170,
            "offs": rec_offs,
            "stock": rec_stock,
            "patch": rec_patch,
        },
    }


def parse_words_header(path: Path) -> dict:
    text = read_text(path)
    words = []
    for m in re.finditer(
        r"\{\s*(0x[0-9a-fA-F]+)\s*,\s*\{([^}]*)\}\s*,\s*\{([^}]*)\}\s*\}",
        section(text, "static const struct ram_word ram_words[] = {"),
    ):
        addr = int(m.group(1), 16)
        stock = hexbytes(m.group(2))
        patch = hexbytes(m.group(3))
        if not (len(stock) == len(patch) == 4):
            die("%s: ram word at 0x%x is not four bytes" % (path.name, addr))
        if stock == patch:
            die("%s: ram word at 0x%x has identical bytes" % (path.name, addr))
        check_cp_route(addr, 4, "RAM word in " + path.name)
        words.append((addr, stock, patch))
    guards = []
    for m in re.finditer(
        r"\{\s*(0x[0-9a-fA-F]+)\s*,\s*(\d+)\s*,\s*\{([^}]*)\}\s*\}",
        section(text, "static const struct ram_guard ram_guards[] = {"),
    ):
        addr = int(m.group(1), 16)
        length = int(m.group(2))
        data = hexbytes(m.group(3))[:length]
        if len(data) != length or not 1 <= length <= 16:
            die("%s: bad guard at 0x%x" % (path.name, addr))
        check_cp_route(addr, length, "RAM guard in " + path.name)
        guards.append((addr, data))
    if not words:
        die("%s: no ram words" % path.name)
    return {
        "name": path.stem.replace("expected_words_", ""),
        "path": path,
        "sites": words,
        "guards": guards,
    }


def parse_dmm_header(path: Path) -> dict:
    text = read_text(path)

    def words(sec: str, pattern: str) -> list:
        return [tuple(int(x, 16) if x.startswith("0x") else int(x) for x in m.groups())
                for m in re.finditer(pattern, sec)]

    sites = []
    for m in re.finditer(r"\{\s*(0x[0-9a-fA-F]+)\s*,\s*\{([^}]*)\}\s*,\s*\{([^}]*)\}\s*\}",
                         section(text, "static const struct dmm_site dmm_sites[] = {")):
        addr = int(m.group(1), 16)
        stock = hexbytes(m.group(2))
        patch = hexbytes(m.group(3))
        if not (len(stock) == len(patch) == 4) or stock == patch:
            die("%s: bad dmm site at 0x%x" % (path.name, addr))
        check_cp_route(addr, 4, "DMM word in " + path.name)
        sites.append((addr, stock, patch))

    def records(header: str) -> list:
        out = []
        for m in re.finditer(r"\{\s*(0x[0-9a-fA-F]+)\s*,\s*(0x[0-9a-fA-F]+|\d+)\s*,\s*\{([^}]*)\}\s*\}",
                             section(text, header)):
            out.append((int(m.group(1), 16), int(m.group(2), 0), hexbytes(m.group(3))))
        return out

    recs = records("static const struct dmm_rec dmm_recs[] = {")
    parents = records("static const struct dmm_rec dmm_parents[] = {")
    busy = []
    m = re.search(r"static const u32 dmm_busy_keys\[\] = \{([^}]*)\};", text)
    if m:
        busy = [int(t, 16) for t in re.findall(r"0x([0-9a-fA-F]+)", m.group(1))]
    m_fit = re.search(r"static const u32 dmm_fit\[2\] = \{ (\d+)U, (\d+)U \};", text)
    if not m_fit:
        die("%s: dmm_fit missing" % path.name)
    if len(recs) != len(sites) or not parents:
        die("%s: DMM site/record count mismatch" % path.name)
    for addr, off, data in recs:
        if len(data) != 20 or off not in (8, 12):
            die("%s: bad dmm record at 0x%x" % (path.name, addr))
        check_cp_route(addr, 20, "DMM record in " + path.name)
    for addr, off, data in parents:
        if len(data) != 20 or off != 0xFF:
            die("%s: bad dmm parent at 0x%x" % (path.name, addr))
        check_cp_route(addr, 20, "DMM parent in " + path.name)
    return {
        "name": DMM_DESIGN,
        "path": path,
        "sites": sites,
        "recs": recs,
        "parents": parents,
        "busy": busy,
        "new_size": int(m_fit.group(1)),
        "fit_units": int(m_fit.group(2)),
    }


def parse_mp_header(path: Path, design: Path) -> dict:
    text = read_text(path)
    d = json.loads(read_text(design))
    code_map = {}
    for p in d.get("patches", []):
        code_map[(p["binary"], int(p["file_off"], 16))] = bool(p.get("code"))
    sites, guards = [], []
    for header, binary, target in (
        ("static const struct mp_site mp_av[] = {", "av-cam.bin", TARGET_AVCAM),
        ("static const struct mp_site mp_lm[] = {", "libmpr.so", TARGET_LIBMPR),
    ):
        for m in re.finditer(
            r"\{\s*(0x[0-9a-fA-F]+)\s*,\s*(\d+)\s*,\s*(\d+)\s*,\s*\{([^}]*)\}\s*,\s*\{([^}]*)\}\s*\}",
            section(text, header),
        ):
            off = int(m.group(1), 16)
            length = int(m.group(2))
            kind = int(m.group(3))
            stock = hexbytes(m.group(4))[:length]
            patch = hexbytes(m.group(5))[:length]
            if len(stock) != length or len(patch) != length:
                die("%s: bad mp entry at 0x%x" % (path.name, off))
            if kind == 1:
                if stock == patch:
                    die("%s: mp site at 0x%x has identical bytes" % (path.name, off))
                key = (binary, off)
                if key not in code_map:
                    die("%s: no design entry for %s 0x%x" % (path.name, binary, off))
                code = code_map[key]
                if target == TARGET_AVCAM and code:
                    die("%s: av-cam code site at 0x%x is not supported" % (path.name, off))
                if not 1 <= length <= 32:
                    die("%s: mp site at 0x%x length %d" % (path.name, off, length))
                sites.append((target, off, stock, patch, code))
            elif kind == 0:
                if not 1 <= length <= 16:
                    die("%s: mp guard at 0x%x length %d" % (path.name, off, length))
                guards.append((target, off, stock))
            else:
                die("%s: unknown mp kind %d" % (path.name, kind))
    if not sites:
        die("%s: no mp sites" % path.name)
    return {
        "name": path.stem.replace("expected_mp_", ""),
        "path": path,
        "sites": sites,
        "guards": guards,
    }


def digest(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()[:16]


class Emitter:
    def __init__(self, kit: Path, helper: Path) -> None:
        self.kit = kit
        self.helper = helper
        self.t = Tables()
        self.lines: list[str] = []

    def emit(self, text: str = "") -> None:
        self.lines.append(text)

    def patches(self, name: str, sites, include_code: bool = True) -> str:
        rows = []
        for site in sites:
            target, addr, stock, patch = site[0], site[1], site[2], site[3]
            code = site[4] if include_code and len(site) > 4 else 0
            so, po = self.t.add(stock, patch)
            rows.append("    { 0x%08xu, %uu, %uu, %uu, %uu, %uu }," %
                        (addr, so, po, len(stock), target, 1 if code else 0))
        self.emit("static const struct aog_patch %s[] = {" % name)
        for row in rows:
            self.emit(row)
        self.emit("};")
        self.emit("#define %s_COUNT %uu" % (name.upper(), len(rows)))
        self.emit()
        return name

    def guards(self, name: str, guards) -> str:
        rows = []
        for target, addr, data in guards:
            bo = len(self.t.patch)
            self.t.patch += data
            rows.append("    { 0x%08xu, %uu, %uu, %uu, 0u }," % (addr, bo, len(data), target))
        if not rows:
            self.emit("static const struct aog_guard %s[] = { { 0u, 0u, 0u, 0u, 0u } };" % name)
            self.emit("#define %s_COUNT 0u" % name.upper())
            self.emit()
            return name
        self.emit("static const struct aog_guard %s[] = {" % name)
        for row in rows:
            self.emit(row)
        self.emit("};")
        self.emit("#define %s_COUNT %uu" % (name.upper(), len(rows)))
        self.emit()
        return name

    def record(self, rec: dict) -> str:
        so, po = self.t.add(rec["stock"], rec["patch"])
        oo = self.t.add_offs(rec["offs"])
        self.emit("static const struct aog_record aog_record_%s = {" % rec["name"])
        self.emit("    0x%08xu, 0x%xu, %uu, 0u, %uu, %uu, %uu," % (
            rec["mode_id"], rec["rec_size"], len(rec["offs"]), oo, so, po))
        self.emit("};")
        self.emit()
        return "aog_record_" + rec["name"]

    def dmm(self, dmm: dict) -> None:
        rows = []
        for addr, stock, patch in dmm["sites"]:
            so, po = self.t.add(stock, patch)
            rows.append("    { 0x%08xu, %uu, %uu }," % (addr, so, po))
        self.emit("static const struct aog_dmm_word aog_dmm_sites[] = {")
        for row in rows:
            self.emit(row)
        self.emit("};")
        self.emit("#define AOG_DMM_SITE_COUNT %uu" % len(rows))
        self.emit()

        self.emit("static const struct aog_dmm_rec aog_dmm_records[] = {")
        for addr, off, data in dmm["recs"]:
            self.emit("    { 0x%08xu, %d, { %s } }," % (addr, off, ", ".join("0x%02x" % b for b in data)))
        self.emit("};")
        self.emit("#define AOG_DMM_RECORD_COUNT %uu" % len(dmm["recs"]))
        self.emit()

        self.emit("static const struct aog_dmm_rec aog_dmm_parents[] = {")
        for addr, _off, data in dmm["parents"]:
            self.emit("    { 0x%08xu, -1, { %s } }," % (addr, ", ".join("0x%02x" % b for b in data)))
        self.emit("};")
        self.emit("#define AOG_DMM_PARENT_COUNT %uu" % len(dmm["parents"]))
        self.emit()

        if dmm["busy"]:
            self.emit("static const uint32_t aog_dmm_busy_keys[] = { %s };" %
                      ", ".join("0x%03xu" % k for k in dmm["busy"]))
            self.emit("#define AOG_DMM_BUSY_COUNT %uu" % len(dmm["busy"]))
        else:
            self.emit("static const uint32_t aog_dmm_busy_keys[] = { 0u };")
            self.emit("#define AOG_DMM_BUSY_COUNT 0u")
        self.emit()
        self.emit("static const struct aog_dmm aog_dmm = {")
        self.emit("    aog_dmm_sites, AOG_DMM_SITE_COUNT,")
        self.emit("    aog_dmm_records, AOG_DMM_RECORD_COUNT,")
        self.emit("    aog_dmm_parents, AOG_DMM_PARENT_COUNT,")
        self.emit("    aog_dmm_busy_keys, AOG_DMM_BUSY_COUNT,")
        self.emit("    0x%08xu, %uu" % (dmm["new_size"], dmm["fit_units"]))
        self.emit("};")
        self.emit()

    def blobs(self) -> None:
        self.emit("static const uint8_t aog_stock[] = {")
        self._hexlines(self.t.stock)
        self.emit("};")
        self.emit()
        self.emit("static const uint8_t aog_patch[] = {")
        self._hexlines(self.t.patch)
        self.emit("};")
        self.emit()
        self.emit("static const uint16_t aog_offs[] = {")
        vals = ["0x%04x" % int.from_bytes(self.t.offs[i:i + 2], "little")
                for i in range(0, len(self.t.offs), 2)]
        for i in range(0, len(vals), 12):
            self.emit("    " + ", ".join(vals[i:i + 12]) + ",")
        self.emit("};")
        self.emit()

    def _hexlines(self, data: bytes) -> None:
        for i in range(0, len(data), 16):
            self.emit("    " + ", ".join("0x%02x" % b for b in data[i:i + 16]) + ",")


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--kit", type=Path, default=DEFAULT_KIT, help="a7cii-open-gate-test checkout")
    ap.add_argument("--out", type=Path, default=DEFAULT_OUT, help="output header")
    ap.add_argument("--check", action="store_true", help="verify the inputs only; write nothing")
    args = ap.parse_args()

    kit = args.kit.resolve()
    helper = kit / "windows" / "tools" / "camera_tests" / "CT6_memory_read_check" / "helper"
    designs = kit / "windows" / "tools" / "modding" / "designs"
    if not helper.is_dir():
        die("kit helper directory not found: %s" % helper)
    if not designs.is_dir():
        die("kit design directory not found: %s" % designs)

    def hp(name: str) -> Path:
        return helper / name

    sensors = {mode: {fam: parse_sites_header(hp("expected_sites_%s.h" % d))
                      for fam, d in fams.items()}
               for mode, fams in SENSOR_DESIGN.items()}
    outputs = {mode: parse_words_header(hp("expected_words_%s.h" % d))
               for mode, d in OUT_DESIGN.items()}
    encoders = {mode: parse_mp_header(hp("expected_mp_%s.h" % d), designs / ("%s.json" % d))
                for mode, d in ENC_DESIGN.items()}
    lcd = parse_words_header(hp("expected_words_%s.h" % LCD_DESIGN))
    dmm = parse_dmm_header(hp("expected_dmm_%s.h" % DMM_DESIGN))

    for mode in sensors:
        for fam in sensors[mode]:
            if sensors[mode][fam]["record"]["mode_id"] != (0x8C0 if fam == "ntsc" else 0x880):
                die("unexpected record mode id in %s/%s" % (mode, fam))
            check_no_overlap([(a, len(st)) for a, st, _pa in sensors[mode][fam]["sites"]],
                             "sensor sites %s/%s" % (mode, fam))
    for mode in outputs:
        check_no_overlap([(a, len(st)) for a, st, _pa in outputs[mode]["sites"]] +
                         [(a, len(d)) for a, d in outputs[mode]["guards"]],
                         "output words %s" % mode)
    check_no_overlap([(a, len(st)) for a, st, _pa in lcd["sites"]] +
                     [(a, len(d)) for a, d in lcd["guards"]], "lcd words")
    for mode in encoders:
        for target in (TARGET_AVCAM, TARGET_LIBMPR):
            rows = [(off, len(st)) for tgt, off, st, _pa, _c in encoders[mode]["sites"] if tgt == target]
            rows += [(off, len(d)) for tgt, off, d in encoders[mode]["guards"] if tgt == target]
            check_no_overlap(rows, "encoder %s target %d" % (mode, target))

    e = Emitter(kit, helper)
    e.emit("/* Generated by tools/gen_a7c2_tables.py -- do not edit.")
    e.emit(" * Source: a7cii-open-gate-test, windows/tools/camera_tests/CT6_memory_read_check/helper")
    e.emit(" * Headers: helper/expected_*.h (checked there against A7 C II 2.01).")
    e.emit(" * Designs:")
    for p in sorted(set([x["path"] for mode in sensors for x in sensors[mode].values()] +
                        [x["path"] for x in outputs.values()] + [x["path"] for x in encoders.values()] +
                        [lcd["path"], dmm["path"]])):
        e.emit(" *   %-34s sha256:%s" % (p.name, digest(p)))
    e.emit(" * Do not edit; rerun the generator after the kit changes. */")
    e.emit("#ifndef A7C2_OPEN_GATE_TABLES_H")
    e.emit("#define A7C2_OPEN_GATE_TABLES_H")
    e.emit()
    e.emit("#include <stdint.h>")
    e.emit()
    e.emit("/* Addresses the module routes through Pilot (patch/pilot_cp_mem.c) and /dev/mem. */")
    e.emit("#define AOG_CP_CODE_START    0x%08Xul" % CP_CODE_START)
    e.emit("#define AOG_CP_CODE_END      0x%08Xul" % CP_CODE_END)
    e.emit("#define AOG_CP_IMAGE_RO_END  0x%08Xul" % CP_IMAGE_RO_END)
    e.emit("#define AOG_CP_SELF_START    0x%08Xul" % CP_SELF_START)
    e.emit("#define AOG_CP_SELF_END      0x%08Xul" % CP_SELF_END)
    e.emit("#define AOG_AVCAM_PHYS       0x%08XULL" % AVCAM_PHYS)
    e.emit("#define AOG_REC_IMAGER       0x%08Xul" % REC_IMAGER)
    e.emit("#define AOG_REC_CTRL_DRVPARAM 0x%Xul" % REC_CTRL_DRVPARAM)
    windows = cp_windows()
    e.emit("/* The form-0 CP patch windows of patch.a7c2.json (VA = file offset + 0x108000):")
    e.emit(" * readonly-exec-flag (XN cleared), receiver-hook, uipc-v4-handler and the")
    e.emit(" * handler's live PTCH status page (LE32 0x50544348).  All must be present before a UIPC")
    e.emit(" * write; see patch/cp/a7c2_uipc_v4/README.md. */")
    e.emit("struct aog_cp_window { const char *id; uint32_t va; uint16_t len; const uint8_t *sig; };")
    for i, (wid, va, sig) in enumerate(windows):
        e.emit("static const uint8_t aog_cp_sig_%d[%d] = { %s };" %
               (i, len(sig), ", ".join("0x%02x" % b for b in sig)))
    e.emit("static const struct aog_cp_window aog_cp_windows[] = {")
    for i, (wid, va, sig) in enumerate(windows):
        e.emit('    { "%s", 0x%08xu, %uu, aog_cp_sig_%d },' % (wid, va, len(sig), i))
    e.emit("};")
    e.emit("#define AOG_CP_WINDOW_COUNT %uu" % len(windows))
    e.emit()
    e.emit("enum {")
    e.emit("    AOG_TGT_CP = 0,     /* coprocessor address; Pilot picks UIPC or /dev/pcidma */")
    e.emit("    AOG_TGT_LIBMPR = 1, /* offset inside the mapped libmpr.so */")
    e.emit("    AOG_TGT_AVCAM = 2   /* offset inside av-cam.bin (physical 0x401000000) */")
    e.emit("};")
    e.emit()
    e.emit("struct aog_patch {")
    e.emit("    uint32_t addr;      /* CP address, libmpr.so offset or av-cam.bin offset */")
    e.emit("    uint32_t stock_off; /* into aog_stock */")
    e.emit("    uint32_t patch_off; /* into aog_patch */")
    e.emit("    uint16_t len;")
    e.emit("    uint8_t target;")
    e.emit("    uint8_t code;       /* 1: instruction bytes (libmpr .text) */")
    e.emit("};")
    e.emit()
    e.emit("struct aog_guard {")
    e.emit("    uint32_t addr;")
    e.emit("    uint32_t bytes_off; /* into aog_patch (a guard is compared, never written) */")
    e.emit("    uint16_t len;")
    e.emit("    uint8_t target;")
    e.emit("    uint8_t reserved;")
    e.emit("};")
    e.emit()
    e.emit("struct aog_record {")
    e.emit("    uint32_t mode_id;   /* the stored drive-parameter record to find */")
    e.emit("    uint32_t rec_size;")
    e.emit("    uint16_t off_count;")
    e.emit("    uint16_t reserved;")
    e.emit("    uint32_t offs_off;  /* into aog_offs: the bytes of the record that change */")
    e.emit("    uint32_t stock_off;")
    e.emit("    uint32_t patch_off;")
    e.emit("};")
    e.emit()
    e.emit("struct aog_cp_sensor {")
    e.emit("    const struct aog_patch *sites;")
    e.emit("    uint32_t site_count;")
    e.emit("    const struct aog_record *record;")
    e.emit("};")
    e.emit()
    e.emit("struct aog_words {")
    e.emit("    const struct aog_patch *sites;")
    e.emit("    uint32_t site_count;")
    e.emit("    const struct aog_guard *guards;")
    e.emit("    uint32_t guard_count;")
    e.emit("};")
    e.emit()
    e.emit("struct aog_enc {")
    e.emit("    const struct aog_patch *sites;")
    e.emit("    uint32_t site_count;")
    e.emit("    const struct aog_guard *guards;")
    e.emit("    uint32_t guard_count;")
    e.emit("};")
    e.emit()
    e.emit("struct aog_dmm_word { uint32_t addr, stock_off, patch_off; };")
    e.emit("struct aog_dmm_rec { uint32_t addr; int16_t site_off; uint8_t file[20]; };")
    e.emit("struct aog_dmm {")
    e.emit("    const struct aog_dmm_word *sites;")
    e.emit("    uint32_t site_count;")
    e.emit("    const struct aog_dmm_rec *records;")
    e.emit("    uint32_t record_count;")
    e.emit("    const struct aog_dmm_rec *parents;")
    e.emit("    uint32_t parent_count;")
    e.emit("    const uint32_t *busy_keys;")
    e.emit("    uint32_t busy_count;")
    e.emit("    uint32_t new_unit_size;")
    e.emit("    uint32_t fit_units;")
    e.emit("};")
    e.emit()
    e.emit("struct aog_state {")
    e.emit("    const char *name;")
    e.emit("    const struct aog_dmm *dmm;")
    e.emit("    const struct aog_cp_sensor *sensor;")
    e.emit("    const struct aog_words *output;")
    e.emit("    const struct aog_enc *encoder;")
    e.emit("    const struct aog_words *lcd;")
    e.emit("};")
    e.emit()

    # sensor tables + records
    for mode in ("4k", "57k"):
        for fam in ("ntsc", "pal"):
            s = sensors[mode][fam]
            name = "aog_%s_%s_sensor" % (mode, fam)
            e.emit("/* %s/%s: %s, %d sites + the 0x%x stored record of mode 0x%x */" % (
                mode, fam, s["path"].name, len(s["sites"]), s["record"]["rec_size"], s["record"]["mode_id"]))
            e.patches(name + "_sites", split_cp_sites([(TARGET_CP, a, st, pa) for a, st, pa in s["sites"]]))
            rec = dict(s["record"])
            rec["name"] = "%s_%s" % (mode, fam)
            e.record(rec)
            e.emit("static const struct aog_cp_sensor %s = { %s_sites, %s_SITES_COUNT, &aog_record_%s_%s };" % (
                name, name, name.upper(), mode, fam))
            e.emit()

    # output / lcd words
    for mode, design in OUT_DESIGN.items():
        w = outputs[mode]
        name = "aog_%s_output" % mode
        e.emit("/* %s: %s, %d words, %d guards */" % (mode, design, len(w["sites"]), len(w["guards"])))
        e.patches(name + "_sites", split_cp_sites([(TARGET_CP, a, st, pa) for a, st, pa in w["sites"]]))
        e.guards(name + "_guards", [(TARGET_CP, a, d) for a, d in w["guards"]])
        e.emit("static const struct aog_words %s = { %s_sites, %s_SITES_COUNT, %s_guards, %s_GUARDS_COUNT };" % (
            name, name, name.upper(), name, name.upper()))
        e.emit()

    e.emit("/* rear screen at 3:2 with the focus frames: %s, %d words, %d guards */" % (
        LCD_DESIGN, len(lcd["sites"]), len(lcd["guards"])))
    e.patches("aog_lcd_sites", split_cp_sites([(TARGET_CP, a, st, pa) for a, st, pa in lcd["sites"]]))
    e.guards("aog_lcd_guards", [(TARGET_CP, a, d) for a, d in lcd["guards"]])
    e.emit("static const struct aog_words aog_lcd = { aog_lcd_sites, AOG_LCD_SITES_COUNT, aog_lcd_guards, AOG_LCD_GUARDS_COUNT };")
    e.emit()

    # encoders
    for mode, design in ENC_DESIGN.items():
        enc = encoders[mode]
        name = "aog_%s_encoder" % mode
        e.emit("/* %s: %s, %d sites, %d guards */" % (mode, design, len(enc["sites"]), len(enc["guards"])))
        e.patches(name + "_sites", enc["sites"])
        e.guards(name + "_guards", enc["guards"])
        e.emit("static const struct aog_enc %s = { %s_sites, %s_SITES_COUNT, %s_guards, %s_GUARDS_COUNT };" % (
            name, name, name.upper(), name, name.upper()))
        e.emit()

    e.dmm(dmm)

    e.emit("/* [mode][family]: mode 0 = 4K 3840x2560, mode 1 = 5.7K 5760x3840;")
    e.emit(" * family 0 = NTSC (record mode 0x8c0), family 1 = PAL (0x880). */")
    e.emit("static const struct aog_state aog_states[2][2] = {")
    for mode in ("4k", "57k"):
        e.emit("    {")
        for fam in ("ntsc", "pal"):
            e.emit("        { \"%s-%s\", &aog_dmm, &aog_%s_%s_sensor, &aog_%s_output, &aog_%s_encoder, &aog_lcd }," % (
                mode, fam, mode, fam, mode, mode))
        e.emit("    },")
    e.emit("};")
    e.emit()
    e.emit("#endif /* A7C2_OPEN_GATE_TABLES_H */")

    # blobs last: their offsets are already fixed above
    lines = list(e.lines)
    blob_lines = []
    saved = e.lines
    e.lines = blob_lines
    e.blobs()
    e.lines = saved
    states_at = next(i for i, line in enumerate(lines) if line.startswith("static const struct aog_state aog_states"))
    lines[states_at:states_at] = blob_lines
    out_text = "\n".join(lines) + "\n"

    stats = {
        "kit": str(kit),
        "header_sha256": hashlib.sha256(out_text.encode()).hexdigest(),
        "stock_bytes": len(e.t.stock),
        "patch_bytes": len(e.t.patch),
        "offs_bytes": len(e.t.offs),
        "sites": {mode: {fam: len(sensors[mode][fam]["sites"]) for fam in sensors[mode]} for mode in sensors},
        "output": {mode: len(outputs[mode]["sites"]) for mode in outputs},
        "encoder": {mode: len(encoders[mode]["sites"]) for mode in encoders},
        "lcd": len(lcd["sites"]),
    }
    if args.check:
        if args.out.is_file():
            actual = hashlib.sha256(args.out.read_bytes()).hexdigest()
            stats["out_sha256"] = actual
            stats["up_to_date"] = actual == stats["header_sha256"]
        print(json.dumps(stats, indent=2, sort_keys=True))
        return
    args.out.write_text(out_text, encoding="utf8", newline="\n")
    stats["out"] = str(args.out)
    print(json.dumps(stats, indent=2, sort_keys=True))


if __name__ == "__main__":
    main()

