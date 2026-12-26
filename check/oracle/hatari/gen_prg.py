"""Write the Hatari WD1772 oracle inputs: a TOS-less 68000 program and a
synthetic .ST disk.

The program runs from Hatari's --tos none test mode. It selects drive A,
side 0, and for each step of the script writes the FDC through the ST's
DMA chip (mode register $FF8606, data $FF8604), then waits for INTRQ on
MFP GPIP bit 5 ($FFFA01) and reads the status register. Hatari's
--trace fdc log gives the time of every register write, of INTRQ and of
command completion. Type II reads go to RAM at $80000 by DMA.

usage: gen_prg.py OUTDIR
"""

import struct
import sys

FDC = 0xFF8604
MODE = 0xFF8606
GPIP = 0xFFFA01
PSG_SEL = 0xFF8800
PSG_DATA = 0xFF8802


def w16(v):
    return struct.pack(">H", v & 0xFFFF)


def w32(v):
    return struct.pack(">I", v & 0xFFFFFFFF)


class Prog:
    def __init__(self):
        self.code = b""

    def move_b_imm(self, imm, addr):
        self.code += w16(0x13FC) + w16(imm & 0xFF) + w32(addr)

    def move_w_imm(self, imm, addr):
        self.code += w16(0x33FC) + w16(imm) + w32(addr)

    def read_w(self, addr):
        self.code += w16(0x3039) + w32(addr)

    def delay(self, n):
        self.code += w16(0x323C) + w16(n) + w16(0x51C9) + w16(0xFFFE)

    def wait_intrq(self):
        self.code += w16(0x0839) + w16(5) + w32(GPIP) + w16(0x66F6)

    def reg_w(self, reg, val):
        self.move_w_imm(0x80 | (reg << 1), MODE)
        self.delay(4)
        self.move_w_imm(val, FDC)
        self.delay(4)

    def status(self):
        self.move_w_imm(0x80, MODE)
        self.delay(4)
        self.read_w(FDC)

    def dma_read_setup(self, addr, count):
        self.move_b_imm(addr >> 16, 0xFF8609)
        self.move_b_imm(addr >> 8, 0xFF860B)
        self.move_b_imm(addr, 0xFF860D)
        self.move_w_imm(0x190, MODE)
        self.move_w_imm(0x090, MODE)
        self.move_w_imm(count, FDC)

    def end(self):
        self.code += w16(0x60FE)

    def prg(self):
        hdr = w16(0x601A) + w32(len(self.code)) + w32(0) + w32(0) + w32(0) + w32(0) + w32(0) + w16(1)
        return hdr + self.code


SCRIPT = [
    ("cmd", 0x03),
    ("reg", 3, 5),
    ("cmd", 0x13),
    ("cmd", 0x53),
    ("cmd", 0x73),
    ("cmd", 0x33),
    ("cmd", 0x43),
    ("cmd", 0x23),
    ("reg", 3, 2),
    ("cmd", 0x17),
    ("cmd", 0x00),
    ("reg", 3, 2),
    ("cmd", 0x11),
    ("cmd", 0x02),
    ("reg", 3, 3),
    ("cmd", 0x1C),
    ("rd", 1),
    ("rd", 9),
    ("rd", 10),
    ("cmd", 0xC0),
    ("cmd", 0xC4),
    ("cmd", 0xD0),
]


def build():
    p = Prog()
    p.move_b_imm(7, PSG_SEL)
    p.move_b_imm(0xC0, PSG_DATA)
    p.move_b_imm(14, PSG_SEL)
    p.move_b_imm(0x05, PSG_DATA)
    p.delay(2000)
    for step in SCRIPT:
        if step[0] == "cmd":
            p.reg_w(0, step[1])
            p.delay(40)
            p.wait_intrq()
            p.status()
        elif step[0] == "reg":
            p.reg_w(step[1], step[2])
        elif step[0] == "rd":
            p.dma_read_setup(0x80000, 1)
            p.move_w_imm(0x84, MODE)
            p.delay(4)
            p.move_w_imm(step[1], FDC)
            p.delay(4)
            p.move_w_imm(0x80, MODE)
            p.delay(4)
            p.move_w_imm(0x80, FDC)
            p.delay(40)
            p.wait_intrq()
            p.status()
        p.delay(500)
    p.end()
    return p.prg()


def disk():
    out = bytearray()
    for track in range(80):
        for sector in range(1, 10):
            out += bytes(((track * 59) + (sector * 37) + i * 13 + 1) & 0xFF for i in range(512))
    return bytes(out)


def main():
    out = sys.argv[1]
    with open(out + "/fdc.prg", "wb") as f:
        f.write(build())
    with open(out + "/disk.st", "wb") as f:
        f.write(disk())


main()
