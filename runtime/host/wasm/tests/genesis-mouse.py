"""Build the authored mouse cartridge for the WASI mouse transport test."""

from pathlib import Path
import struct
import sys

MARK, TICK, BAD, X, Y, SEEN, HELD, MOVES = range(0, 16, 2)
RH, LH = 0x10, 0x1a
MTRACE, RH_TRACE, LH_TRACE = 0x40, 0x80, 0xc0
PACKET = 0x100
RAM = 0xff0000
DATA, CTRL = 0xa10003, 0xa10009
ENTRY = 0x400


class M68k:
    def __init__(self):
        self.code = bytearray()
        self.labels = {}
        self.branches = []

    def w(self, *words):
        self.code.extend(struct.pack(f'>{len(words)}H', *words))

    def abs(self, op, addr):
        self.w(op, addr >> 16, addr & 0xffff)

    def label(self, name):
        assert name not in self.labels
        self.labels[name] = len(self.code)

    def b(self, condition, label):
        self.branches.append((len(self.code) + 2, label))
        self.w(0x6000 | condition << 8, 0)

    def imm(self, addr, val, word=False):
        self.w(0x33fc if word else 0x13fc, val, addr >> 16, addr & 0xffff)

    def load(self, r, addr, word=False):
        self.abs((0x3039 if word else 0x1039) | r << 9, addr)

    def store(self, r, addr):
        self.abs(0x33c0 | r, addr)

    def lea(self, a, addr):
        self.abs(0x41f9 | a << 9, addr)

    def bit(self, r, bit):
        self.w(0x0800 | r, bit)

    def inc(self, offset):
        self.abs(0x5279, RAM + offset)

    def moveq(self, val, r):
        self.w(0x7000 | r << 9 | (val & 255))

    def move(self, source, dest):
        self.w(0x3000 | dest << 9 | source)

    def push_trace(self, r, a):
        self.w(0x30c0 | a << 9 | r)

    def finalize(self):
        for at, label in self.branches:
            struct.pack_into('>h', self.code, at, self.labels[label] - at)
        return self.code


def rom_image(topology):
    tap = topology == 'tap'


    header = (15, 0, 0, 0, 15, 2, 15, 15, 15) if tap else (11, 15, 15)
    payload = len(header)
    m = M68k()
    m.w(0x46fc, 0x2700)
    m.imm(0xc00004, 0x8144, word=True)
    m.imm(0xa11100, 0x0100, word=True)
    m.imm(DATA, 0x60)
    m.imm(CTRL, 0x60)
    m.moveq(0, 0)
    for off in range(0, 0x100, 2):
        m.store(0, RAM + off)
    m.moveq(120, 2)
    m.moveq(88, 3)
    m.moveq(0, 4)
    m.moveq(0, 5)
    m.lea(0, RAM + MTRACE)
    m.lea(1, RAM + RH_TRACE)
    m.lea(2, RAM + LH_TRACE)
    for i, word in enumerate((0x726c, 0x6d73, 0x8ba7, 0x19c6, 0xd0f3, 0x2e45, 0x6b91, 0x44c0)):
        m.imm(RAM + 0x180 + 2 * i, word, word=True)
    m.imm(RAM + MARK, 0x4d53, word=True)

    for condition, label in ((6, 'outside_vblank'), (7, 'inside_vblank')):
        m.label(label)
        m.w(0x0839, 3, 0xc0, 5)
        m.b(condition, label)
    m.w(0x5244)
    for i in range(payload + 6):
        m.imm(DATA, 0x20 if i % 2 == 0 else 0)
        if not tap:

            m.w(*([0x4e71] * 54))
        m.abs(0x13f9, DATA)
        m.w(0x00ff, PACKET + i)
    m.imm(DATA, 0x60)
    for i, value in enumerate(header):
        m.load(0, RAM + PACKET + i)
        m.w(0x0200, 15, 0x0c00, value)
        m.b(6, 'bad')
    m.load(6, RAM + PACKET + payload)
    m.w(0x0206, 15, 0x0c06, 4)
    m.b(4, 'bad')
    m.moveq(0, 7)
    for axis, (op, r) in enumerate(((0xd440, 2), (0x9640, 3))):
        m.moveq(0, 0)
        m.load(0, RAM + PACKET + payload + 2 + 2 * axis)
        m.load(1, RAM + PACKET + payload + 3 + 2 * axis)
        m.w(0x0200, 15, 0x0201, 15, 0xe948, 0x8001)
        m.bit(6, axis)
        m.b(7, f'nonnegative{r}')
        m.w(0x0440, 256)
        m.label(f'nonnegative{r}')
        m.w(op, 0x8e40)
    m.w(0x4a47)
    m.b(7, 'no_motion')
    for reg, limit in ((2, 319), (3, 223)):
        m.w(0x4a40 | reg)
        m.b(10, f'cursor_nonnegative{reg}')
        m.moveq(0, reg)
        m.label(f'cursor_nonnegative{reg}')
        m.w(0x0c40 | reg, limit)
        m.b(15, f'cursor_in_bounds{reg}')
        m.w(0x303c | reg << 9, limit)
        m.label(f'cursor_in_bounds{reg}')
    m.inc(MOVES)

    m.w(0x0c79, 8, 0x00ff, MOVES)
    m.b(4, 'no_motion')
    m.push_trace(2, 0)
    m.push_trace(3, 0)
    m.label('no_motion')
    m.store(2, RAM + X)
    m.store(3, RAM + Y)

    m.moveq(0, 0)
    m.load(0, RAM + PACKET + payload + 1)
    m.w(0x0200, 15)
    m.store(0, RAM + HELD)
    m.abs(0x8179, RAM + SEEN)
    m.move(0, 1)
    m.w(0xbb41)
    m.move(1, 7)
    m.w(0xce45, 0xc240)
    m.move(0, 5)



    for primary, base, a in ((0, RH, 1), (1, LH, 2)):
        other = 1 - primary
        m.bit(1, other)
        m.b(7, f'no_secondary{a}')
        m.inc(base + 2)
        m.label(f'no_secondary{a}')
        m.bit(7, primary)
        m.b(7, f'no_fall{a}')
        m.inc(base + 4)
        m.label(f'no_fall{a}')
        m.bit(1, primary)
        m.b(7, f'no_rise{a}')
        m.inc(base)
        m.load(6, RAM + base + 8, word=True)
        m.moveq(1, 0)
        m.w(0x4a46)
        m.b(7, f'single{a}')
        m.move(4, 0)
        m.w(0x9046, 0x0c40, 32)
        m.b(2, f'late{a}')
        m.inc(base + 6)
        m.imm(RAM + base + 8, 0, word=True)
        m.moveq(2, 0)
        m.b(0, f'trace{a}')
        m.label(f'late{a}')
        m.moveq(1, 0)
        m.label(f'single{a}')
        m.store(4, RAM + base + 8)
        m.label(f'trace{a}')
        m.w(0x0c79, 6, 0x00ff, base)
        m.b(4, f'no_rise{a}')
        m.push_trace(2, a)
        m.push_trace(3, a)
        m.push_trace(0, a)
        m.label(f'no_rise{a}')
    m.store(4, RAM + TICK)
    m.b(0, 'outside_vblank')
    m.label('bad')
    m.inc(BAD)
    m.b(0, 'outside_vblank')

    rom = bytearray(0x8000)
    struct.pack_into('>II', rom, 0, 0x00fffff0, ENTRY)
    rom[0x100:0x200] = b' ' * 0x100
    rom[0x100:0x110] = b'SEGA MEGA DRIVE '
    title = b'Guest Mouse Fixture'
    for off in (0x120, 0x150):
        rom[off:off + len(title)] = title
    struct.pack_into('>4I', rom, 0x1a0, 0, len(rom) - 1, RAM, 0xffffff)
    rom[0x1f0] = ord('U')
    code = m.finalize()
    rom[ENTRY:ENTRY + len(code)] = code
    struct.pack_into('>H', rom, 0x18e, sum(v[0] for v in struct.iter_unpack('>H', rom[0x200:])) & 0xffff)
    return rom

Path(sys.argv[2]).write_bytes(rom_image(sys.argv[1]))
