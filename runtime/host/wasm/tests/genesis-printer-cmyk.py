#!/usr/bin/env python3
"""Generate and check an authored Genesis ROM that calculates and prints CMYK."""
import argparse
from pathlib import Path
import struct

RGB = [(255, 255, 255), (0, 0, 0), (0, 255, 255), (255, 0, 255), (255, 255, 0),
       (200, 100, 20), (100, 200, 20), (20, 100, 200), (100, 20, 200)]
CMYK = bytes.fromhex('00000000 000000ff ff000000 00ff0000 0000ff00 0064b437 6400b437 b4640037 64b40037')
FIRST_ROW = bytes.fromhex('ffffff 000000 00ffff ff00ff ffff00 ffff00 ffff00 00ffff ff00ff')
RAM_BASE = 0xff0100


def rom_image(mutant):
    code = []

    def emit(*words):
        code.extend(words)

    def write(address, value, word=False):
        emit(0x33fc if word else 0x13fc, value, address >> 16, address & 0xffff)

    def branch(opcode):
        emit(opcode, 0)
        return len(code) - 1

    def bind(offset):
        code[offset] = ((len(code) - offset) * 2) & 0xffff

    def wire(value):
        for bit in range(7, -1, -1):
            data = 0xfc | ((value >> bit) & 1)
            write(0xa10005, data)
            write(0xa10005, data | 2)
        write(0xa10005, 0xfb)
        write(0xa10005, 0xff)

    emit(0x46fc, 0x2700, 0x41f9, RAM_BASE >> 16, RAM_BASE & 0xffff)
    write(0xc00004, 0x8144, True)
    for red, green, blue in RGB:
        emit(0x103c, red, 0x123c, green, 0x143c, blue, 0x4600, 0x4601, 0x4602, 0x1600)
        for reg in (1, 2):
            emit(0xb600 | reg)
            minimum = branch(0x6300)
            emit(0x1600 | reg)
            bind(minimum)
        if mutant:
            emit(0x4203)
        emit(0x9003, 0x9203, 0x9403, 0x10c0, 0x10c1, 0x10c2, 0x10c3)
    write(0xa10005, 0xff)
    write(0xa1000b, 7)
    for plane, ink in [(2, 4), (0, 2), (1, 1), (3, 0)]:
        for value in [0x1b, ord('r'), ink, 0x1b, ord('L'), len(RGB), 0]:
            wire(value)
        for col in range(len(RGB)):
            address = RAM_BASE + 4 * col + plane
            emit(0x0839, 7, address >> 16, address & 0xffff)
            white = branch(0x6700)
            wire(128)
            done = branch(0x6000)
            bind(white)
            wire(0)
            bind(done)
        wire(13)
    write(RAM_BASE + len(CMYK), 0x5a)
    emit(0x60fe)
    program = struct.pack(f'>{len(code)}H', *code)
    begin = 0x400
    rom = bytearray(0x8000)
    rom[:8] = struct.pack('>II', 0xffff00, begin)
    rom[0x100:0x200] = b' ' * 256
    rom[0x100:0x110] = b'SEGA MEGA DRIVE '
    rom[0x120:0x12d] = rom[0x150:0x15d] = b'CMYK WITNESS '
    rom[0x1a0:0x1b0] = struct.pack('>IIII', 0, len(rom) - 1, 0xff0000, 0xffffff)
    rom[0x1f0] = ord('U')
    assert begin + len(program) <= len(rom)
    rom[begin:begin + len(program)] = program
    checksum = sum(w for (w,) in struct.iter_unpack('>H', rom[0x200:])) & 0xffff
    rom[0x18e:0x190] = struct.pack('>H', checksum)
    return bytes(rom)


def main():
    cli = argparse.ArgumentParser()
    cli.add_argument('mode', choices=['rom', 'red-rom', 'ram', 'red-ram', 'ppm'])
    cli.add_argument('file', type=Path)
    args = cli.parse_args()
    if args.mode in ('rom', 'red-rom'):
        args.file.write_bytes(rom_image(args.mode == 'red-rom'))
        return
    data = args.file.read_bytes()
    if args.mode == 'ppm':
        expected = b'P6\n9 16\n255\n' + FIRST_ROW * 2 + b'\xff' * (len(FIRST_ROW) * 14)
        assert data == expected, f'unexpected printer pixels: {data[:65].hex()}'
    else:
        assert data[0x100 + len(CMYK)] == 0x5a, 'guest did not finish the print stream'
        actual = data[0x100:0x100 + len(CMYK)]
        if args.mode == 'red-ram':
            assert actual != CMYK and actual[3::4] == bytes(len(RGB)), actual.hex()
        else:
            assert actual == CMYK, actual.hex()
        print(f'{args.mode} exact guest CMYK {actual.hex()}')


if __name__ == '__main__':
    main()
