"""Replay the AP test fixture through the actual CP 2.00 display handler."""
import argparse
import struct
import subprocess
from pathlib import Path
from unicorn import Uc, UC_ARCH_ARM, UC_MODE_THUMB, UC_HOOK_CODE
from unicorn.arm_const import UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R4, UC_ARM_REG_LR, UC_ARM_REG_PC, UC_ARM_REG_SP


def verify(fw, panel, fixture):
    blob = subprocess.check_output([fixture, fw])
    cpu = Uc(UC_ARCH_ARM, UC_MODE_THUMB)
    cpu.mem_map(0x100000, 0x2200000)
    cpu.mem_write(0x108000, fw.read_bytes())
    cpu.mem_map(0xf42a7000, 4096)
    for path in panel.glob('*.bin'):
        cpu.mem_write(int(path.stem, 16), path.read_bytes())
    event_offset, = struct.unpack_from('<I', blob)
    blob = blob[4:]
    cpu.mem_write(0xba78f6, blob[:4])
    blob = blob[4:]
    cpu.mem_write(0x54d344, blob[:4])
    cpu.mem_write(0x5965e4, blob[4:3676])
    state, = struct.unpack_from('<I', blob, 3676)
    size = (len(blob)-3680)//6
    stop = 0x1300000

    def run(addr, arg=0, route=0):
        cpu.reg_write(UC_ARM_REG_SP, stop+0x8000)
        cpu.reg_write(UC_ARM_REG_LR, stop+1)
        cpu.reg_write(UC_ARM_REG_R0, arg)
        cpu.reg_write(UC_ARM_REG_R1, route)
        cpu.emu_start(addr+1, stop, count=60000)
        assert cpu.reg_read(UC_ARM_REG_PC) == stop
        assert cpu.reg_read(UC_ARM_REG_SP) == stop+0x8000

    def refresh():
        cpu.mem_write(0x229a890, struct.pack('<I',1))
        run(0xbc64fe)
        assert cpu.mem_read(0x229a890,4) == bytes(4)
        return struct.unpack('<6I',cpu.mem_read(state+size,24))

    callback = []
    cpu.hook_add(UC_HOOK_CODE, lambda uc, addr, length, arg: callback.append(addr),
                 begin=0x5965e4, end=0x59743b)
    cpu.mem_write(0x19ca308, struct.pack('<5I',1,3,1,3,3))
    run(0xbc60d4)
    raw = cpu.mem_read(0x226e474, 408)
    for i in range(6):
        cmd = blob[3680+i*size:3680+(i+1)*size]
        cpu.mem_write(state, cmd)
        assert cpu.mem_read(0x229a890,4) == bytes(4)
        run(0xba78de)
        receipt = struct.unpack('<14I',cpu.mem_read(state+size,56))
        seq, status, red, mid, ctrl, _ = receipt[:6]
        assert receipt[6:] == (2*i+1,0,i+1,i+1,i+1,i+1,i+1,1), receipt
        run(0xba78de)
        assert struct.unpack('<I',cpu.mem_read(state+size+32,4))[0] == i+1
        print(seq, status, red, mid, ctrl)
        assert seq == i+1 and status == 1 and ctrl & 1
        assert red == (569 if i in (0,2) else 512)
        assert cpu.mem_read(0x226e474,408) == raw
        for c, addr in enumerate((0xf42a7400,0xf42a7480,0xf42a7c00)):
            stock = struct.unpack('<49H',cpu.mem_read(0x226e4ca+112*c,98))
            expected = tuple(round(1280*(n/1280)**(2**(-.35))) for n in stock) if i in (3,5) else stock
            assert struct.unpack('<49H',cpu.mem_read(addr,98)) == expected
    print('Six live commits with no Sony reloads, duplicate events ignored')
    # Firmware reloads brightness-specific samples without another AP edit.
    # Move the whole midpoint neighborhood: 600 alone would exceed the
    # next real panel knot (536), correctly triggering LCD_UNSUPPORTED.
    cpu.mem_write(0x226e4ca, struct.pack('<49H', *(25*i for i in range(25)),
                                       *(600+680*i//24 for i in range(1,25))))
    seq, status, _, mid, *_ = refresh()
    assert seq == 6 and status == 1 and mid == round(1280*(600/1280)**(2**(-.35)))
    # Independently replay the stock neutral midpoint observed on the LCD.
    cpu.mem_write(0x226e4ca, struct.pack('<49H', *(21*i for i in range(25)),
                                       *(504+776*i//24 for i in range(1,25))))
    assert refresh()[3] == 616
    counters = struct.unpack('<14I',cpu.mem_read(state+size,56))
    assert counters[6:10] == (12,2,6,6)
    assert counters[12:] == (6,1)
    # A new command while the EVF is on cannot touch P1. A firmware
    # reload on that same generation must never count as a live commit.
    cpu.mem_write(state, blob[3680:3680+size])
    cpu.mem_write(0x229a9bc,struct.pack('<I',1))
    previous = cpu.mem_read(0xf42a7000,4096)
    run(0xba78de)
    assert previous == cpu.mem_read(0xf42a7000,4096)
    receipt = struct.unpack('<14I',cpu.mem_read(state+size,56))
    assert receipt[12:] == (1,4) and receipt[8] == 6
    assert refresh()[1] == 4
    assert cpu.mem_read(0xf42a7430,2) == struct.pack('<H',504)
    cpu.mem_write(0x229a9bc,bytes(4))
    cpu.mem_write(0xf42a7314,bytes(4))
    assert refresh()[1] == 2
    cpu.mem_write(0x226e4ca+96,struct.pack('<H',1100))
    assert refresh()[1] == 3
    # EVF shares P1, even if the LCD flags have not yet changed.
    src = stop+0x1000
    samples = struct.pack('<147H', *([i*26 for i in range(48)]+[1280])*3)
    cpu.mem_write(src, samples)
    cpu.mem_write(src+320, struct.pack('<9H',512,0,0,0,512,0,0,0,512))
    cpu.mem_write(state+size, bytes(24))
    cpu.reg_write(UC_ARM_REG_R4, 2)
    run(callback[0]-event_offset, src, 1)
    assert cpu.mem_read(state+size,24) == bytes(24)
    assert cpu.mem_read(0xf42a7400,98) == samples[:98]
    cpu.mem_write(state, bytes(4))
    cpu.reg_write(UC_ARM_REG_R4, 0)
    run(callback[0]-event_offset, src, 1)
    assert cpu.mem_read(state+size,24) == bytes(24)
    assert cpu.mem_read(0xf42a7400,98) == samples[:98]
    print('LCD commit, compare, brightness reload, inactive screen, control and range checks passed')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for field in ('fw', 'panel', 'fixture'):
        parser.add_argument(field, type=Path)
    verify(**vars(parser.parse_args()))
