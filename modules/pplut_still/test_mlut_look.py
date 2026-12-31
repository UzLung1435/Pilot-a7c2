"""Run both generated FW 2.00 Thumb hooks with mocked VFX calls (pip install unicorn)."""
import re
import struct
from pathlib import Path

from unicorn import Uc, UC_ARCH_ARM, UC_MODE_THUMB, UC_HOOK_CODE
from unicorn.arm_const import (UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2,
                               UC_ARM_REG_R3, UC_ARM_REG_SP, UC_ARM_REG_LR,
                               UC_ARM_REG_PC)

CODE, CTRL, STATE, STACK, END = 0x10000, 0x20000, 0x30000, 0x70000, 0x90000


def exercise(lv):
    name = "lv" if lv else "tanzaku"
    src = Path(__file__).with_name(f"cp_{name}_stub.h").read_text("ascii")
    blob = bytearray(int(x, 16) for x in re.findall(r"0x(..)u", src.split("StubPatch")[1]))
    bases = dict(CODE=CODE, CTRL=CTRL, TZ_STATE=STATE, LV_STATE=STATE + 256)
    for off, key in re.findall(r"\{(\d+)u, CP_STILL_RELOC_(\w+)\}", src):
        offset = int(off)
        addend, = struct.unpack_from("<I", blob, offset)
        struct.pack_into("<I", blob, offset, bases[key] + addend)
    cpu = Uc(UC_ARCH_ARM, UC_MODE_THUMB)
    cpu.mem_map(0, 0x2000000)
    cpu.mem_map(0xf4000000, 0x400000)
    cpu.mem_write(CODE, bytes(blob))

    def put(addr, *words):
        cpu.mem_write(addr, struct.pack(f"<{len(words)}I", *words))

    updates = []
    events = []
    fail = False

    def firmware(uc, pc, size, data):
        if CODE <= pc < CODE + len(blob):
            return
        rc = 0
        if pc == 0x4dbe2c:
            put(uc.reg_read(UC_ARM_REG_R1), 42)
        elif pc == 0xb96862:
            events.append("pre")
        elif pc == 0xb96d66:
            events.append("post")
        elif pc == 0x542344:
            updates.append(uc.reg_read(UC_ARM_REG_R2))
            events.append("update")
            # Synchronous completion through the actual relocated callback.
            uc.reg_write(UC_ARM_REG_R0, int(fail))
            uc.reg_write(UC_ARM_REG_PC, uc.reg_read(UC_ARM_REG_R3))
            return
        elif pc == 0x4d9a3c:
            rc = 1
        else:
            assert pc in (0x5e62b4, 0xb95eba, 0xb96c88, 0x541974), hex(pc)
        uc.reg_write(UC_ARM_REG_R0, rc)
        uc.reg_write(UC_ARM_REG_PC, uc.reg_read(UC_ARM_REG_LR))

    cpu.hook_add(UC_HOOK_CODE, firmware)
    put(CTRL, 1, 1, 0, 1)
    put(0x15bf3c8, 0x20974000, 8, 0x2097fb80, 8, 0xbb80, 0x7c)
    put(0x15bf420, 77)
    put(0x19ca038, 0x200000)
    put(0x40098, 1, 0, 0x30000000, 8, 0x2aa000)
    put(0x50000, (682 << 16) | 1024, 0, 1)
    put(0x60000, 42)

    def frame(gamut, target=0, color=1):
        put(0x15bfe58, 10, 0, gamut, color, target)
        put(STACK, 0x50000 if lv else 0, 0x60000)
        for i, arg in enumerate([0, 0x40000 if lv else 0, 0, 0]):
            cpu.reg_write(UC_ARM_REG_R0 + i, arg)
        cpu.reg_write(UC_ARM_REG_SP, STACK)
        cpu.reg_write(UC_ARM_REG_LR, END | 1)
        cpu.emu_start(CODE | 1, END, count=10000)
        assert cpu.reg_read(UC_ARM_REG_PC) == END

    # Same addresses, payload sequence and AP generation throughout.
    frame(1)
    frame(1, color=0)
    frame(0)
    frame(0)
    frame(1)
    frame(1, 1)
    frame(0, 1)
    assert updates == [6, 9, 6, 5, 8], updates
    assert events == ["pre", "update"] + ["post", "pre", "update"] * 4, events
    fail = True
    frame(1)
    fail = False
    frame(1)
    assert updates[-2:] == [6, 6], updates
    print(name, "PASS", updates)


if __name__ == "__main__":
    exercise(False)
    exercise(True)
