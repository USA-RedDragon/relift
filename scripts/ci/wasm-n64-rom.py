"""Write a Nintendo 64 test cartridge: the CPU draws a 320 by 240 picture that follows the A and B buttons.

The boot code at 0x80001000 programs VI for a 16-bit picture at 0x300000, then forever reads controller 1
through the PIF joybus (an SI DMA of a one-command block and back) and fills the picture with a pattern added
to the button word, so no RDP or Vulkan is involved.
Usage: wasm-n64-rom.py OUTPUT.z64   (needs the repository's relift-n64-formats synth; run from the repository root)
"""
import struct
import subprocess
import sys

OUT = sys.argv[1]
root = __import__('pathlib').Path(__file__).resolve().parents[2]
base = subprocess.run(['cargo', 'run', '-q', '-p', 'relift-n64-formats', '--example', 'synth_loop'], cwd=root,
                      check=True, stdout=subprocess.PIPE).stdout
rom = bytearray(base)

words = []
labels = {}
fixups = []
T0, T1, T2, T3, T4, T5, T6, T7, S0, S1 = 8, 9, 10, 11, 12, 13, 14, 15, 16, 17


def i(op, rs, rt, imm):
    words.append(op << 26 | rs << 21 | rt << 16 | imm & 0xFFFF)


def lui(rt, v): i(0x0F, 0, rt, v)
def ori(rt, rs, v): i(0x0D, rs, rt, v)
def andi(rt, rs, v): i(0x0C, rs, rt, v)
def addiu(rt, rs, v): i(0x09, rs, rt, v)
def sw(rt, off, base): i(0x2B, base, rt, off)
def lw(rt, off, base): i(0x23, base, rt, off)
def sh(rt, off, base): i(0x29, base, rt, off)
def nop(): words.append(0)
def r(funct, rd, rs, rt, sa=0): words.append(rs << 21 | rt << 16 | rd << 11 | sa << 6 | funct)
def sll(rd, rt, sa): r(0x00, rd, 0, rt, sa)
def srl(rd, rt, sa): r(0x02, rd, 0, rt, sa)
def or_(rd, rs, rt): r(0x25, rd, rs, rt)
def addu(rd, rs, rt): r(0x21, rd, rs, rt)
def label(n): labels[n] = len(words)
def branch(op, rs, rt, name):
    fixups.append((len(words), name))
    i(op, rs, rt, 0)
def bne(rs, rt, name): branch(0x05, rs, rt, name)
def li(rt, v):
    lui(rt, v >> 16)
    ori(rt, rt, v & 0xFFFF)


VI = [0x00003002, 0x00300000, 320, 0x200, 0, 0x03E52239, 0x20D, 0xC15, 0x0C150C15, 0x006C02EC, 0x0025 << 16 | 0x01FF,
      0x000E0204, 0x200, 0x400]
def draw_pad():
    li(T0, 0xA4400000)
    for k, w in enumerate(VI):
        li(T1, w)
        sw(T1, 4 * k, T0)
    li(T2, 0xA4800000)
    li(T3, 0xA0100000)
    label('main')
    li(T1, 0x01040100)
    sw(T1, 0, T3)
    li(T1, 0x000000FE)
    sw(T1, 4, T3)
    for k in range(2, 15):
        sw(0, 4 * k, T3)
    li(T1, 1)
    sw(T1, 60, T3)
    li(T1, 0x100000)
    sw(T1, 0, T2)
    li(T1, 0x1FC007C0)
    sw(T1, 0x10, T2)
    label('w1')
    lw(T1, 0x18, T2)
    andi(T1, T1, 3)
    bne(T1, 0, 'w1')
    nop()
    li(T1, 0x100000)
    sw(T1, 0, T2)
    li(T1, 0x1FC007C0)
    sw(T1, 4, T2)
    label('w2')
    lw(T1, 0x18, T2)
    andi(T1, T1, 3)
    bne(T1, 0, 'w2')
    nop()
    lw(T4, 0, T3)
    lw(T5, 4, T3)
    andi(T4, T4, 0xFF)
    sll(T4, T4, 8)
    srl(T5, T5, 24)
    or_(T4, T4, T5)
    ori(T4, T4, 1)
    li(T6, 0xA0300000)
    li(T7, 76800)
    label('fill')
    andi(S1, T7, 0x3E)
    addu(S1, S1, T4)
    sh(S1, 0, T6)
    addiu(T6, T6, 2)
    addiu(T7, T7, -1)
    bne(T7, 0, 'fill')
    nop()
    li(T1, 0)
    bne(T3, 0, 'main')
    nop()


def draw_si_probe():
    li(T0, 0xA4400000)
    for k, w in enumerate([0x00003003, *VI[1:]]):
        li(T1, w)
        sw(T1, 4 * k, T0)
    li(T2, 0xA4800000)
    li(T3, 0xA0100000)
    li(S0, 0)
    label('probe_frame')
    lw(T1, 0x10, T0)
    andi(T1, T1, 0xFFFE)
    li(T4, 40)
    bne(T1, T4, 'probe_frame')
    nop()
    addiu(S0, S0, 1)
    li(T6, 0xA0300000)

    def paint(reg, at):
        andi(T5, reg, 0xFF)
        sll(T5, T5, 24)
        ori(T5, T5, 0x43FF)
        li(T7, 320 * 8)
        label(f'paint_{at}')
        sw(T5, 0, T6)
        addiu(T6, T6, 4)
        addiu(T7, T7, -1)
        bne(T7, 0, f'paint_{at}')
        nop()

    li(T4, 0xA7)
    paint(T4, 'magic')
    paint(S0, 'sequence')
    for slot, (cmd, count) in enumerate(((0, 3), (1, 4), (1, 4))):
        packet = bytes((1, count, cmd)) + bytes(count) + b'\xFE'
        packet = packet.ljust(63, b'\0') + b'\x01'
        for k, (word,) in enumerate(struct.iter_unpack('>I', packet)):
            li(T1, word)
            sw(T1, 4 * k, T3)
        for dma in (0x10, 4):
            li(T1, 0x100000)
            sw(T1, 0, T2)
            li(T1, 0x1FC007C0)
            sw(T1, dma, T2)
            wait = f'probe_wait_{slot}_{dma}'
            label(wait)
            lw(T1, 0x18, T2)
            andi(T1, T1, 3)
            bne(T1, 0, wait)
            nop()
        for offset in (1, *range(3, 3 + count)):
            i(0x24, T3, T4, offset)
            paint(T4, f'{slot}_{offset}')
    bne(T3, 0, 'probe_frame')
    nop()


if sys.argv[2:] == ['--si-probe']:
    draw_si_probe()
elif sys.argv[2:]:
    raise SystemExit('usage: wasm-n64-rom.py OUTPUT.z64 [--si-probe]')
else:
    draw_pad()
for at, name in fixups:
    words[at] |= (labels[name] - at - 1) & 0xFFFF
for k, w in enumerate(words):
    rom[0x1000 + 4 * k:0x1004 + 4 * k] = struct.pack('>I', w)
open(OUT, 'wb').write(rom)
