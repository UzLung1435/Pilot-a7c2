#!/usr/bin/env python3
"""IDAPython layout setup for ILCE-A7C2 4.39 (broom) cpapp-b.bin.

Run inside IDA: File -> Script command... (Alt+F7), language Python, then paste
`exec(open(r"<this file>").read())`, or use File -> Script file...

IDA cannot auto-detect this image: it is a raw ARM/Thumb mixed binary with an
identity-mapped live segment table at VA 0x128000. Reload the file FIRST with:

    File type ............ Binary file / COM (raw, no ELF header)
    Processor type ....... ARM Little-endian [ARM]   (NOT ARM64 / AArch64)
    Bitness ............... 32-bit
    Loading address ....... 0x108000                 (VA = file offset + 0x108000)
    File offset ........... 0
    Length ................ 0x1140B80  (18,090,880 B)
    Create ROM segment .... yes
    Segment register T ..... 0 (ARM) by default; flip to 1 for Thumb regions
    Auto-analysis ......... off (raw ARM/Thumb mix gives bogus linear disasm)

Live segment table at file 0x20000 (VA 0x128000), 4 identity-mapped groups:

    grp  VA          size        PA          r3 flag   XN
    1    0x128000    0x00B07FC8  0x128000    0xF       0   code/header
    2    0xC30000    0x00497000  0xC30000    0xD       1   readonly-data (shape 0 flips to 0xF/XN=0)
    3    0x10C7000    0x00143000  0x10C7000    0xC       0   initialized-data
    4    0x120A000    0x0097BF5C  0x120A000    0xC       0   runtime (RAM to 0x1B85F5C)

File-backed VA range is only 0x108000..0x1248B80; everything above that is
runtime/BSS and must NOT be created as a byte-backed segment.

Key anchors (VA / file offset / state):
    0x108000   / 0x0        ARM    loader stub 04109fe5...
    0x128000   / 0x20000    DATA   live segment header (0x17C bytes)
    0x1084EC   / 0x4EC      ARM    mov r3,#0xD  -> shape 0 patch 0F30A0E3
    0x1084F4   / 0x4F4      ARM    stock ldr r2,[r4,#0x13c] (form 1 site, deprecated)
    0x4B3AC6   / 0x3ABAC6   Thumb  bl that differs from 2.01 (context only)
    0x4B3B0A   / 0x3ABB0A   Thumb  receiver hook 307818B1 -> B0F3CBB1
    0xBEC28E   / 0xAE428E   Thumb  osal_msg_size
    0xC63EA4   / 0xB5BEA4   Thumb  cave / 884 B uipc_v4 handler
    0xC64220   / 0xB5C220   DATA   PTCH status page
    0x5E1F58   / 0x4D9F58   ARM    veneer target
    0x565300   / 0x45D300   ARM    free_msg target
"""

import ida_segment
import ida_bytes
import ida_name
import ida_kernwin
import idaapi

BASE = 0x108000
FILE_END = 0x1248B80

# name, start VA, end VA, class, permissions, default T
SEGMENTS = [
    ("BOOT",     0x108000, 0x128000, "CODE", 5, 0),
    ("CP_HDR",   0x128000, 0xC30000, "CODE", 5, 0),
    ("RODATA",   0xC30000, 0x10C7000, "DATA", 5, 0),
    ("INITDATA", 0x10C7000, 0x120A000, "DATA", 6, 0),
    ("RUNTIME",  0x120A000, FILE_END, "DATA", 6, 0),
]

ANCHORS = [
    ("cp_loader",        0x108000,  0, "ARM loader stub"),
    ("cp_seg_header",    0x128000,  0, "live segment header, 0x17C bytes"),
    ("cp_shape0_flag",   0x1084EC,  0, "mov r3,#0xD -> #0xF (XN off)"),
    ("cp_form1_site",    0x1084F4,  0, "stock ldr r2,[r4,#0x13c]"),
    ("cp_recv_fn",       0x4B3A7C,  1, "route 0x90030001 receiver task (Thumb)"),
    ("cp_recv_hook",     0x4B3B0A,  1, "30 78 18 B1 -> B0 F3 CB B1"),
    ("cp_osal_msg_size", 0xBEC28E,  1, "ldr r0,[r0,#-8]; bx lr (Thumb)"),
    ("cp_cave",          0xC63EA4,  1, "884 B uipc_v4 handler, zero-run 8320 B"),
    ("cp_status_page",   0xC64220,  0, "PTCH ACK page"),
    ("cp_veneer_target", 0x5E1F58,  0, "ARM target of handler veneer"),
    ("cp_free_msg",      0x565300,  0, "ARM target"),
]


RELOAD_HINT = ("Clean path: File -> New / reopen cpapp-b.bin as Binary file / COM,\n"
               "processor ARM Little-endian [ARM], 32-bit,\n"
               "LOADING ADDRESS 0x108000, length 0x1140B80, auto-analysis OFF.")

# If the IDB was reloaded as 32-bit ARM but with loading address 0 (base 0),
# move the whole database to 0x108000 instead of forcing yet another reopen.
AUTO_REBASE = True


def _idb_state():
    import ida_ida
    import ida_segment
    seg0 = ida_segment.getnseg(0)          # 9.4: get_first_seg() can be None/falsy
    return {
        "proc": ida_ida.inf_get_procname() or "",
        "is64": ida_ida.inf_is_64bit(),
        "bitness": ida_ida.inf_get_app_bitness(),
        "qty": ida_segment.get_segm_qty(),
        "first_ea": ida_segment.get_first_segment_ea(),
        "min_ea": ida_ida.inf_get_min_ea(),
        "max_ea": ida_ida.inf_get_max_ea(),
        "seg0": "%s..%s" % (hex(seg0.start_ea), hex(seg0.end_ea)) if seg0 is not None else None,
    }


def _print_state(st):
    print("IDB: proc=%s 64bit=%s app_bitness=%s seg_qty=%d first_ea=%s "
          "min_ea=%s max_ea=%s seg0=%s"
          % (st["proc"], st["is64"], st["bitness"], st["qty"],
             hex(st["first_ea"]), hex(st["min_ea"]), hex(st["max_ea"]), st["seg0"]))


def _prepare_idb():
    """Validate processor/address domain, optionally rebase, return the BOOT segment."""
    st = _idb_state()
    _print_state(st)
    if st["is64"] or st["bitness"] == 64 or "arm" not in st["proc"].lower():
        raise SystemExit("WRONG PROCESSOR: reload as 32-bit ARM Little-endian [ARM].\n"
                         + RELOAD_HINT)
    if st["qty"] == 0:
        raise SystemExit("NO SEGMENTS: analysis may still be running; wait, or reload.\n"
                         + RELOAD_HINT)
    if st["min_ea"] != BASE:
        if st["min_ea"] == 0 and AUTO_REBASE:
            print("base 0 detected -> rebasing the IDB by +0x%X ..." % BASE)
            rc = ida_segment.rebase_program(BASE, ida_segment.MSF_FIXONCE | ida_segment.MSF_SILENT)
            if rc != 0:
                raise SystemExit("rebase_program failed (rc=%s); use the clean reload path.\n%s"
                                 % (rc, RELOAD_HINT))
            st = _idb_state()
            _print_state(st)
            print("NOTE: functions auto-created at base 0 moved with the IDB; they are mostly "
                  "bogus ARM disasm of Thumb code. Reanalyze/delete them when convenient.")
        if st["min_ea"] != BASE:
            raise SystemExit("WRONG LOAD ADDRESS: min_ea=%s, want 0x108000.\n%s"
                             % (hex(st["min_ea"]), RELOAD_HINT))
    seg = ida_segment.getseg(BASE) or ida_segment.getnseg(0)
    if seg is None:
        raise SystemExit("cannot find a segment covering 0x108000; " + RELOAD_HINT)
    print("BOOT segment: 0x%X..0x%X" % (seg.start_ea, seg.end_ea))
    return seg


def _set_default_t(ea, value):
    """idc.set_default_sreg_value(ea, "T", v) works on 9.x; fall back to ida_segregs."""
    try:
        import idc
        if idc.set_default_sreg_value(ea, "T", value):
            return True
    except Exception:
        pass
    try:
        import ida_idp
        import ida_segregs
        rg = ida_idp.str2sreg("T")
        if rg != -1 and ida_segregs.set_default_sreg_value_ea(ea, rg, value):
            return True
    except Exception as exc:
        print("  T default failed: %s" % exc)
    return False


def _apply(s, name, start, end, cls, perm, treg):
    if s.start_ea != start:
        ida_segment.set_segm_start(s.start_ea, start, 0)
    if s.end_ea != end:
        ida_segment.set_segm_end(s.start_ea, end, 0)
    ida_segment.set_segm_name(s, name)
    s.perm = perm
    s.bitness = 1  # 32-bit
    try:
        ida_segment.set_segm_class(s, cls)
    except Exception:
        try:
            import idc
            idc.set_segm_class(s.start_ea, cls)
        except Exception:
            pass
    if not _set_default_t(s.start_ea, treg):
        print("  warning: could not set default T=%d for %s" % (treg, name))


def main():
    first = _prepare_idb()
    print("\nApplying 4.39 CP layout:")
    _apply(first, *SEGMENTS[0])
    for spec in SEGMENTS[1:]:
        s = ida_segment.getseg(spec[1]) or _new_seg(spec[1], spec[2], spec[0], spec[3])
        _apply(s, *spec)
    for name, start, end, cls, perm, treg in SEGMENTS:
        print("  %-9s 0x%08X..0x%08X  %-4s perm=%d T=%d" % (name, start, end, cls, perm, treg))

    print("\nAnchors:")
    for name, va, thumb, note in ANCHORS:
        ida_name.set_name(va, name, ida_name.SN_CHECK)
        idc_set_cmt(va, note)
        if thumb:
            _set_thumb(va)
        print("  0x%08X  T=%d  %-20s %s" % (va, thumb, name, note))
    print("\nDone. Set T=1 (Alt+G) over Thumb code ranges before making functions.")
    ida_kernwin.jumpto(0x4B3B0A)


def _new_seg(start, end, name, cls):
    """IDA 9.x: add_segm(para, start, end, name, sclass, flags); older: segment_t form."""
    ok = False
    try:
        ok = bool(ida_segment.add_segm(0, start, end, name, cls, 0))
    except TypeError:
        pass
    if not ok:
        s = ida_segment.segment_t()
        s.start_ea, s.end_ea, s.bitness = start, end, 1
        try:
            ok = bool(ida_segment.add_segm(s))
        except TypeError:
            ok = bool(ida_segment.add_segm_ex(s, name, cls, 0))
    if not ok:
        raise SystemExit("failed to add segment 0x%X..0x%X (%s)" % (start, end, name))
    return ida_segment.getseg(start)


def idc_set_cmt(va, note):
    try:
        ida_bytes.set_cmt(va, note, False)
        return
    except Exception:
        pass
    try:
        import idc
        idc.set_cmt(va, note, 0)
    except Exception:
        pass


def _set_thumb(va):
    """IDA 9.x: idc.split_sreg_range(ea, "T", 1); older: idc.set_sreg()."""
    done = False
    try:
        import idc
        done = bool(idc.split_sreg_range(va, "T", 1))
    except Exception:
        pass
    if not done:
        # IDA <= 8 had idc.set_sreg(); 9.x removed it in favour of split_sreg_range.
        try:
            import idc
            legacy = getattr(idc, "set_sreg", None)
            if legacy:
                done = bool(legacy(va, "T", 1))
        except Exception:
            pass
    if not done:
        try:
            import ida_idp
            import ida_segregs
            rg = ida_idp.str2sreg("T")
            if rg != -1:
                done = bool(ida_segregs.split_sreg_range(va, rg, 1, 0))
        except Exception:
            pass
    try:
        import ida_ua
        ida_ua.create_insn(va)
    except Exception:
        pass
    return done


if __name__ == "__main__":
    main()
