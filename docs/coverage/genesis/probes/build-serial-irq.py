import struct
import sys
from pathlib import Path

P1_CTRL = 0xA10009
P1_TX = 0xA1000F
P1_RX = 0xA10011
P1_SERIAL = 0xA10013
P2_DATA = 0xA10005
P2_CTRL = 0xA1000B
VDP_CTRL = 0xC00004
LOG = 0xFF0000
RESET, IRQ2, UNEXPECTED = 0x200, 0x500, 0x600

rom = bytearray(65536)
rom[0x100:0x200] = b' ' * 0x100
rom[0x100:0x110] = b'SEGA MEGA DRIVE '
rom[0x120:0x130] = rom[0x150:0x160] = b'SERIAL IRQ PROBE'
rom[0x180:0x18E] = b'GM 00000000-00'
rom[0x190] = ord('J')
rom[0x1F0:0x1F3] = b'JUE'
struct.pack_into('>64I', rom, 0, 0xFFFFF0, RESET, *([UNEXPECTED] * 24), IRQ2, *([UNEXPECTED] * 37))
struct.pack_into('>4I', rom, 0x1A0, 0, len(rom) - 1, 0xFF0000, 0xFFFFFF)

pc = RESET
labels = {}
fixups = []


def word(*words):
    global pc
    struct.pack_into(f'>{len(words)}H', rom, pc, *words)
    pc += 2 * len(words)


def long(value):
    word(value >> 16, value & 0xFFFF)


def label(name):
    assert name not in labels
    labels[name] = pc


def branch(mnemonic, target):
    cc = {'bra': 0, 'bsr': 1, 'bne': 6, 'beq': 7, 'blt': 13}[mnemonic]
    word(0x6000 | (cc << 8))
    fixups.append((pc, target))
    word(0)


def write_byte(value, address):
    word(0x13FC, value)
    long(address)


def write_word(value, address):
    word(0x33FC, value)
    long(address)


def read_log(address, offset):
    word(0x1179)
    long(address)
    word(offset)


def sr(value):
    word(0x46FC, value)


def phase(dn):
    word(0x13C0 | dn)
    long(P2_DATA)


sr(0x2700)
word(0x1039)
long(0xA10001)
word(0x0200, 0x0F)
branch('beq', 'no_tmss')
word(0x23FC)
long(0x53454741)
long(0xA14000)
label('no_tmss')
write_word(0x8104, VDP_CTRL)
write_word(0x8004, VDP_CTRL)
write_word(0x8B00, VDP_CTRL)
write_byte(0, P2_DATA)
write_byte(0x1F, P2_CTRL)
write_byte(0, P1_CTRL)
write_byte(0x10, P1_SERIAL)
write_byte(1, P2_DATA)
write_byte(0x96, P1_TX)
branch('bsr', 'delay')
write_byte(2, P2_DATA)
word(0x13F9)
long(P1_SERIAL)
long(LOG)
write_byte(0x5A, P1_TX)
branch('bsr', 'delay')
word(0x13F9)
long(P1_SERIAL)
long(LOG + 1)

word(0x41F9)
long(LOG + 0x20)
word(0x7403)
label('rx_case')
sr(0x2700)
write_word(0x8B00, VDP_CTRL)
write_byte(0, P1_SERIAL)
word(0x1039)
long(P1_RX)
word(0x4210)
for offset in range(2, 6):
    word(0x4228, offset)
write_byte(0x28, P1_SERIAL)
word(0x0C02, 9)
branch('bne', 'not_th')
write_byte(0, P1_SERIAL)
write_byte(0x80, P1_CTRL)
label('not_th')
word(0x0C02, 8)
branch('beq', 'wait_for_enable')
word(0x0C02, 7)
branch('blt', 'wait_for_enable')
write_word(0x8B08, VDP_CTRL)
sr(0x2000)
label('wait_for_enable')
phase(2)
branch('bsr', 'delay')
word(0x0C02, 8)
branch('bne', 'snapshot')
write_word(0x8B08, VDP_CTRL)
sr(0x2000)
branch('bsr', 'delay')
label('snapshot')
sr(0x2700)
write_word(0x8B00, VDP_CTRL)
word(0x0C02, 4)
branch('beq', 'data_first')
read_log(P1_SERIAL, 2)
read_log(P1_RX, 3)
branch('bra', 'after_data')
label('data_first')
read_log(P1_RX, 3)
read_log(P1_SERIAL, 2)
label('after_data')
read_log(P1_SERIAL, 4)
read_log(P1_RX, 5)
word(0xD0FC, 8, 0x5202, 0x0C02, 10)
branch('bne', 'rx_case')
write_byte(15, P2_DATA)
label('complete')
branch('bra', 'complete')

label('delay')
word(0x323C, 16000)
label('wait')
word(0x5341)
branch('bne', 'wait')
word(0x4E75)

assert pc <= IRQ2
pc = IRQ2
word(0x5210, 0x7010, 0x8002)
phase(0)
phase(2)
word(0x0C10, 8)
branch('bne', 'irq_return')
word(0x3EBC, 0x2200)
label('irq_return')
word(0x4E73)

assert pc <= UNEXPECTED
pc = UNEXPECTED
write_byte(31, P2_DATA)
label('unexpected')
branch('bra', 'unexpected')

for offset, target in fixups:
    displacement = labels[target] - offset
    assert displacement % 2 == 0
    struct.pack_into('>h', rom, offset, displacement)
checksum = sum(value for (value,) in struct.iter_unpack('>H', rom[RESET:])) & 0xFFFF
struct.pack_into('>H', rom, 0x18E, checksum)
Path(sys.argv[1]).write_bytes(rom)
