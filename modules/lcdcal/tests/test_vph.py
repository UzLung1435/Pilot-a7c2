"""Execute stock selectors and register writers with synthetic panel data."""
import struct
import sys
from pathlib import Path
from unicorn import Uc, UC_ARCH_ARM, UC_MODE_THUMB
from unicorn.arm_const import UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_SP, UC_ARM_REG_LR, UC_ARM_REG_PC


def verify(path, snapshot=None):
    cpu = Uc(UC_ARCH_ARM, UC_MODE_THUMB)
    cpu.mem_map(0x100000, 0x1300000)
    cpu.mem_write(0x108000, Path(path).read_bytes())
    cpu.mem_map(0x1400000, 0xf00000)
    cpu.mem_map(0xf42a7000, 4096)
    stop = 0x1300000
    source = 0x2268fa0

    def run(start, end, arg, route):
        cpu.reg_write(UC_ARM_REG_SP, stop+0x8000)
        cpu.reg_write(UC_ARM_REG_LR, stop+1)
        cpu.reg_write(UC_ARM_REG_R0, arg)
        cpu.reg_write(UC_ARM_REG_R1, route)
        cpu.emu_start(start+1, end, count=10000)
        assert cpu.reg_read(UC_ARM_REG_PC) == end

    cpu.mem_write(0x19ca308, struct.pack('<I', 1))
    # ILCE-6700 2.00 rear display log. Replay the whole dirty-flag handler,
    # including calls after the matrix and ramp writers. Unlogged RAM is
    # synthetic. Both enable states must survive exactly as supplied.
    cpu.mem_write(source+0x53e4, struct.pack('<I', 0x00010101))
    cpu.mem_write(0x229a7f8, bytes(4))
    cpu.mem_write(0x229ac6c, bytes(4))
    # Replay the stock MTX2 configuration call separately from the dirty
    # handler. Argument 0x10 selects a different field than other modes.
    for flags, ctrl in [(0x08010101, 0x10101), (0xa8010101, 0x10101),
                        (0x10101, 0x10000)]:
        cpu.mem_write(source + 0x82ac, struct.pack('<I', flags))
        cpu.mem_write(source + 0x53e4, struct.pack('<I', ctrl))
        for mode in (0, 1, 0x10):
            for override in (0, 1):
                cpu.mem_write(source + 0x543b, bytes([override]))
                cpu.mem_write(0xf42a7314, struct.pack('<I', 0xa4))
                run(0xbc60d4, stop, mode, 0)
                control, = struct.unpack('<I', cpu.mem_read(0xf42a7314, 4))
                expected = override if mode == 0x10 else ctrl & 1
                assert control == (0xa4 | expected), (flags, ctrl, mode, override, control)
    print('18 MTX2 initialization cases passed, including the 0x10 alternative')
    cpu.mem_write(source + 0x543b, bytes(1))
    cpu.mem_write(source + 0x53e4, struct.pack('<I', 0x10101))
    # Observed diagonals and Gamma knot 24. Interpolate unobserved knots
    # only to exercise the stock writers, not to predict panel luminance.
    neutral, warm = (512, 512, 512), (569, 499, 429)
    original, high = (504, 500, 508), (616, 612, 620)
    edits = [(warm, original), (neutral, original), (warm, original),
             (neutral, (390, 386, 394)), (neutral, (520, 516, 524)),
             (neutral, high), (neutral, original), (neutral, high)]
    for flags in (0x08010101, 0xa8010101):
        cpu.mem_write(source+0x82ac, struct.pack('<I', flags))
        for enabled in (0, 1):
            cpu.mem_write(0xf42a7314, struct.pack('<I', enabled))
            for (r, g, b), midpoints in edits:
                cpu.mem_write(source+0x54d4, struct.pack('<9H', r,0,0,0,g,0,0,0,b))
                for c, mid in enumerate(midpoints):
                    knots = [mid*i//24 for i in range(25)]
                    knots.extend(mid + (1280-mid)*i//24 for i in range(1, 25))
                    ramp = struct.pack('<49H', *knots)
                    cpu.mem_write(source+0x552a+c*0x70, ramp)
                cpu.mem_write(0x229a890, struct.pack('<I', 1))
                run(0xbc64fe, stop, 0, 0)
                assert cpu.mem_read(0x229a890, 4) == bytes(4)
                assert struct.unpack('<6I', cpu.mem_read(0xf42a7300, 24)) == (
                    r << 16, 0, g << 16, 0, b, enabled)
                for c, addr in enumerate((0xf42a7400, 0xf42a7480, 0xf42a7c00)):
                    assert cpu.mem_read(addr, 98) == cpu.mem_read(source+0x552a+c*0x70, 98)
    print('Mode 0 / kind 0: 32 refreshes acknowledged, MTX2 enable unchanged')
    # The selector-only checks stop inside a block translated above.
    cpu.ctl_flush_tb()
    cpu.mem_write(source+0x82ac, bytes([1, 1, 0, 0]))
    cpu.mem_write(source+0x53e4, bytes([0, 0, 1, 0]))
    for idx in range(-1, 21):
        mode = idx+1 if idx < 4 else idx
        kind = 5 if idx == 4 else 1
        cpu.mem_write(0x229a7f8, struct.pack('<I', mode))
        cpu.mem_write(0x229ac6c, struct.pack('<I', kind))
        matrix = 0x54d4 if idx < 0 else 0x5738+idx*0x82
        curve = 0x552a if idx < 0 else 0x61b6+idx*0x160
        data = struct.pack('<9H', *range(501+idx,510+idx))
        cpu.mem_write(source+matrix, data)
        channels = [struct.pack('<49H', *[i*24+c+idx+1 for i in range(49)]) for c in range(3)]
        for c, values in enumerate(channels):
            cpu.mem_write(source+curve+c*0x70, values)
        run(0x54cac8, 0x54d320, 0, 0)
        stack = cpu.reg_read(UC_ARM_REG_SP)
        assert cpu.mem_read(stack+0x154,18) == data, idx
        assert cpu.mem_read(stack+0x14,294) == b''.join(channels), idx
    if snapshot:
        # Replay the captured CP panel calibration.
        def restore(addr):
            blob = (snapshot / f'{addr:x}.bin').read_bytes()
            cpu.mem_write(addr, blob)
            return blob

        for addr in (0x19ca308, 0x229a7d0, 0x229ac6c, source+0x82ac, source+0x53e4):
            restore(addr)
        data = restore(source+0x54d4)
        raw = restore(source+0x552a)
        channels = [raw[c*112:c*112+98] for c in range(3)]
        run(0x54cac8, 0x54d320, 0, 0)
        stack = cpu.reg_read(UC_ARM_REG_SP)
        assert cpu.mem_read(stack+0x154,18) == data
        assert cpu.mem_read(stack+0x14,294) == b''.join(channels)
        if (snapshot / f'{source+0x53e4:x}.bin').stat().st_size >= 0x58:
            # Replay the entire handler with the captured LCD data. Only
            # the emulated CPU sees the synthetic refresh request.
            for mode in (0, 0x10):
                cpu.mem_write(0xf42a7000, bytes(4096))
                run(0xbc60d4, stop, mode, 0)
                cpu.mem_write(0x229a890, struct.pack('<I', 1))
                run(0xbc64fe, stop, 0, 0)
                assert cpu.mem_read(0x229a890, 4) == bytes(4)
                for c, addr in enumerate((0xf42a7400, 0xf42a7480, 0xf42a7c00)):
                    assert cpu.mem_read(addr, 98) == channels[c]
                matrix = struct.unpack('<9H', data)
                assert struct.unpack('<5I', cpu.mem_read(0xf42a7300, 20)) == (
                    *(matrix[i] << 16 | matrix[i+1] for i in range(0,8,2)), matrix[8])
                def u32(addr):
                    return int.from_bytes(cpu.mem_read(addr, 4), 'little')
                print(f'Snapshot init={mode:#x} MTX2={u32(0xf42a7314)&1} '
                      f'7340[31]={u32(0xf42a7340)>>31} '
                      f'gamma24={[int.from_bytes(ch[48:50], "little") for ch in channels]}')
            # Restore the selector stack for the independent writer checks.
            cpu.ctl_flush_tb()
            run(0x54cac8, 0x54d320, 0, 0)
    run(0xbcb2a2, stop, stack+0x154, 1)
    run(0xbcb3a2, stop, stack+0x14, 1)
    words = struct.unpack('<5I', cpu.mem_read(0xf42a7300,20))
    matrix = [n for word in words[:4] for n in (word >> 16, word & 65535)]
    matrix.append(words[4] & 65535)
    assert tuple(matrix) == struct.unpack('<9H', data)
    for c, addr in enumerate([0xf42a7400,0xf42a7480,0xf42a7c00]):
        v = struct.unpack('<50H', cpu.mem_read(addr,100))
        assert v == struct.unpack('<49H', channels[c]) + (0,), (c, v)
    print('22 source pairs and LCD register writers passed')


if __name__ == '__main__':
    verify(sys.argv[1], Path(sys.argv[2]) if len(sys.argv) > 2 else None)
