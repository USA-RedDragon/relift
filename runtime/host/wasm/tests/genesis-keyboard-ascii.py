"""Author a Genesis keyboard cartridge that logs US ASCII conversions."""

from pathlib import Path
from struct import iter_unpack, pack_into
import sys

ram = 0xff0100
entry = 0x400
data = 0xa10005
plain_at, shifted_at = 0x7000, 0x7100
letters = [0x1c, 0x32, 0x21, 0x23, 0x24, 0x2b, 0x34, 0x33, 0x43, 0x3b, 0x42, 0x4b, 0x3a,
           0x31, 0x44, 0x4d, 0x15, 0x2d, 0x1b, 0x2c, 0x3c, 0x2a, 0x1d, 0x22, 0x35, 0x1a]
symbols = [0x16, 0x1e, 0x26, 0x25, 0x2e, 0x36, 0x3d, 0x3e, 0x46, 0x45,
           0x0e, 0x4e, 0x55, 0x54, 0x5b, 0x5d, 0x4c, 0x52, 0x41, 0x49, 0x4a, 0x29]
keypad = [0x70, 0x69, 0x72, 0x7a, 0x6b, 0x73, 0x74, 0x6c, 0x75, 0x7d, 0x71, 0x80, 0x7c, 0x7b, 0x79]


def image(ignore_caps):
    code, labels, branches = [], {}, []

    def emit(*words):
        code.extend(words)

    def label(name):
        labels[name] = len(code)

    def branch(op, target):
        emit(op, 0)
        branches.append((len(code) - 1, target))

    def lea(reg, addr):
        emit(0x41f9 | reg << 9, addr >> 16, addr & 0xffff)

    def compare(reg, number):
        emit(0x0c40 | reg, number)

    emit(0x46fc, 0x2700, 0x33fc, 0x8144, 0xc0, 4, 0x33fc, 0x0100, 0xa1, 0x1100)
    emit(0x13fc, 0x0060, 0xa1, 0x000b)
    lea(0, data)
    lea(1, ram)
    lea(2, plain_at)
    lea(3, shifted_at)
    for word in (0x9bc6, 0xf35a, 0xe94d, 0xc8d4):
        emit(0x32fc, word)
    emit(0x12bc, 0xff, 0x7800, 0x10bc, 0x0060)
    label('poll')
    for slot in range(13):
        reg = {0: 5, 1: 7, 2: 0, 7: 1, 8: 2, 9: 3, 10: 6}.get(slot, 0)
        emit(0x10bc, 0x20 if slot % 2 == 0 else 0)
        emit(*([0x4e71] * 54))
        emit(0x7000 | reg << 9, 0x1010 | reg << 9, 0x0200 | reg, 0x000f)
    emit(0x10bc, 0x0060)
    for reg, expected in ((5, 1), (7, 3)):
        compare(reg, expected)
        branch(0x6600, 'poll')
    emit(0xe90b, 0x8606)
    for bit, scan in enumerate((0x12, 0x59)):
        compare(3, scan)
        branch(0x6600, f'next_shift{bit}')
        compare(2, 0x0e)
        branch(0x6600, f'shift_break{bit}')
        emit(0x08c4, bit)
        branch(0x6000, 'poll')
        label(f'shift_break{bit}')
        compare(2, 7)
        branch(0x6600, 'poll')
        emit(0x0884, bit)
        branch(0x6000, 'poll')
        label(f'next_shift{bit}')
    compare(2, 0x0e)
    branch(0x6600, 'poll')
    emit(0x4a04)
    branch(0x6600, 'shifted')
    emit(0x1032, 0x3000)
    branch(0x6000, 'caps')
    label('shifted')
    emit(0x1033, 0x3000)
    label('caps')
    if not ignore_caps:
        emit(0x0801, 2)
        branch(0x6700, 'store')
        emit(0x1e32, 0x3000)
        emit(0x0207, 0x00ff)
        compare(7, ord('a'))
        branch(0x6500, 'store')
        compare(7, ord('z'))
        branch(0x6200, 'store')
        emit(0x0a00, 0x20)
    label('store')
    emit(0x12c3, 0x12c0, 0x12bc, 0xff)
    branch(0x6000, 'poll')
    for offset, target in branches:
        code[offset] = ((labels[target] - offset) * 2) & 0xffff

    rom = bytearray(0x8000)
    pack_into('>II', rom, 0, 0xfffff0, entry)
    rom[0x100:0x200] = b' ' * 256
    rom[0x100:0x110] = b'SEGA MEGA DRIVE '
    rom[0x150:0x15b] = b'ASCII TRACE'
    pack_into('>IIII', rom, 0x1a0, 0, len(rom) - 1, 0xff0000, 0xffffff)
    rom[0x1f0] = ord('U')
    assert entry + 2 * len(code) < plain_at
    pack_into(f'>{len(code)}H', rom, entry, *code)
    scans = letters + symbols + keypad
    plain = b'abcdefghijklmnopqrstuvwxyz1234567890`-=[]\\;\',./ 0123456789./*-+'
    shifted = b'ABCDEFGHIJKLMNOPQRSTUVWXYZ!@#$%^&*()~_+{}|:\"<>? 0123456789./*-+'
    for scan, first, second in zip(scans, plain, shifted, strict=True):
        rom[plain_at + scan], rom[shifted_at + scan] = first, second
    pack_into('>H', rom, 0x18e, sum(w for w, in iter_unpack('>H', rom[0x200:])) & 0xffff)
    return bytes(rom)


Path(sys.argv[1]).write_bytes(image('--ignore-caps' in sys.argv[2:]))
