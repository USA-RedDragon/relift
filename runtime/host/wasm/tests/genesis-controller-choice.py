"""Author a cartridge that reports default pads or independent accessory identities in its backdrop."""

from pathlib import Path
from struct import pack, pack_into
from sys import argv

rom = bytearray(65536)
pack_into('>II', rom, 0, 0xfffff0, 0x400)
rom[0x100:0x200] = b' ' * 256
rom[0x100:0x110] = b'SEGA MEGA DRIVE '
rom[0x150:0x162] = b'Controller choices'
pack_into('>IIII', rom, 0x1a0, 0, len(rom) - 1, 0xff0000, 0xffffff)
rom[0x1f0] = ord('U')
words = []
labels = {}
branches = []


def write(value, address, byte=False):
    words.extend((0x13fc if byte else 0x33fc, value, address >> 16, address & 0xffff))


def label(name):
    labels[name] = len(words)


def jump(op, dest):
    branches.append((len(words), dest))
    words.extend((op, 0))


def color(value):
    write(0xc000, 0xc00004)
    write(0, 0xc00004)
    write(value, 0xc00000)


def read_id(port, register):
    data = 0xa10003 + port * 2
    write(0x40, data, byte=True)
    write(0x40, data + 6, byte=True)
    write(0, data, byte=True)
    words.extend((0x1039 | register << 9, data >> 16, data & 0xffff, 0x0200 | register, 15))


def check_six_button(port):
    data = 0xa10003 + port * 2
    for th in (0x40, 0, 0x40, 0):
        write(th, data, byte=True)
        words.extend((0x4e71,) * 4)
    words.extend((0x1039, data >> 16, data & 0xffff, 0x0200, 15, 0x0c00, 0))
    jump(0x6600, 'halt')


write(0x8144, 0xc00004)
color(0x00e)
read_id(0, 0)
read_id(1, 1)
words.extend((0x0c00, 0))
jump(0x6600, 'default')
words.extend((0x0c01, 11))
jump(0x6600, 'halt')
color(0x0e0)
jump(0x6000, 'halt')
label('default')
words.extend((0x0c00, 3))
jump(0x6600, 'halt')
words.extend((0x0c01, 3))
jump(0x6600, 'halt')
check_six_button(0)
check_six_button(1)
color(0xe00)
label('halt')
words.append(0x60fe)
for branch, dest in branches:
    words[branch + 1] = (labels[dest] - branch - 1) * 2 & 65535
rom[0x400:0x400 + len(words) * 2] = pack(f'>{len(words)}H', *words)
pack_into('>H', rom, 0x18e, sum(int.from_bytes(rom[i:i + 2], 'big') for i in range(0x200, len(rom), 2)) & 65535)
Path(argv[1]).write_bytes(rom)
