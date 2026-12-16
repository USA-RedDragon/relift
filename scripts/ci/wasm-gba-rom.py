"""Write a Game Boy Advance test cartridge: a mode 3 picture that changes with the keys.

Every frame the program waits for vertical blank, reads KEYINPUT and fills the
bitmap with a gradient offset by the pressed keys, then waits for the blank to end.
Usage: wasm-gba-rom.py OUTPUT.gba
"""
import struct
import sys

words = []
labels = {}
fixups = []


def op(word):
    words.append(word)


def label(name):
    labels[name] = len(words)


def branch(cond, name):
    fixups.append((len(words), name))
    words.append(cond << 28 | 0xA << 24)


op(0xE3A00404)  # mov r0, #0x04000000
op(0xE3A01B01)  # mov r1, #0x400
op(0xE3811003)  # orr r1, r1, #3
op(0xE1C010B0)  # strh r1, [r0]        DISPCNT: mode 3, BG2
op(0xE3A02406)  # mov r2, #0x06000000  VRAM
op(0xE2805F4C)  # add r5, r0, #0x130   KEYINPUT (r5 = r0 + 0x130)
label("frame")
op(0xE1D030B6)  # ldrh r3, [r0, #6]    VCOUNT
op(0xE35300A0)  # cmp r3, #160
branch(0xB, "frame")  # blt frame
op(0xE1D540B0)  # ldrh r4, [r5]
op(0xE1E04004)  # mvn r4, r4
op(0xE3C44CFC)  # bic r4, r4, #0xFC00
op(0xE1A06002)  # mov r6, r2
op(0xE3A07C96)  # mov r7, #38400       240 x 160 pixels
label("fill")
op(0xE0879304)  # add r9, r7, r4, lsl #6
op(0xE0C690B2)  # strh r9, [r6], #2
op(0xE2577001)  # subs r7, r7, #1
branch(0x1, "fill")  # bne fill
label("blank")
op(0xE1D030B6)  # ldrh r3, [r0, #6]
op(0xE35300A0)  # cmp r3, #160
branch(0xA, "blank")  # bge blank
branch(0xE, "frame")  # b frame
for at, name in fixups:
    words[at] |= (labels[name] - at - 2) & 0xFFFFFF

rom = bytearray(0x400)
rom[0:4] = struct.pack("<I", 0xEA00002E)
for i in range(156):
    rom[4 + i] = (i * 7 + 3) % 256
rom[0xA0:0xAC] = b"RELIFT PAD\0\0"
rom[0xAC:0xB0] = b"RLPD"
rom[0xB0:0xB2] = b"01"
rom[0xB2] = 0x96
for i, w in enumerate(words):
    rom[0xC0 + 4 * i:0xC4 + 4 * i] = struct.pack("<I", w)
rom[0xBD] = (-(sum(rom[0xA0:0xBD]) + 0x19)) & 0xFF
open(sys.argv[1], "wb").write(rom)
