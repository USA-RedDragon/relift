#!/usr/bin/env python3
"""Write the SAM ASIC oracle programs (raw Z80 code loaded at 8000h) into a
directory and print their names.

Each program sets every register it relies on (LMPR 20h, HMPR 02h, the 16
CLUT entries, border, line interrupt, VMPR), fills a screen and then either
spins or probes the ASIC's ports (status, HPEN, LPEN, keyboard) and screen
memory in a loop. Hand-assembled; no ROM needed.
Usage: sam-progs.py OUTDIR [NAME...]
"""
import os
import sys


class Asm:
    def __init__(self, org=0x8000):
        self.org = org
        self.b = bytearray()
        self.labels = {}
        self.fix = []

    def here(self):
        return self.org + len(self.b)

    def label(self, n):
        self.labels[n] = self.here()

    def emit(self, *bs):
        self.b.extend(bs)

    def jr(self, op, n):
        self.emit(op, 0)
        self.fix.append((len(self.b) - 1, n))

    def ld_a(self, v):
        self.emit(0x3E, v & 0xFF)

    def out_n(self, port, v):
        self.ld_a(v)
        self.emit(0xD3, port)

    def ld_bc(self, v):
        self.emit(0x01, v & 0xFF, v >> 8)

    def ld_de(self, v):
        self.emit(0x11, v & 0xFF, v >> 8)

    def ld_hl(self, v):
        self.emit(0x21, v & 0xFF, v >> 8)

    def out_c(self, port_hi, port_lo, v):
        self.ld_bc((port_hi << 8) | port_lo)
        self.ld_a(v)
        self.emit(0xED, 0x79)

    def fill(self, dest, count, xor):
        lbl = f"fill{len(self.b)}"
        self.ld_hl(dest)
        self.ld_de(count)
        self.label(lbl)
        self.emit(0x7D, 0xAC, 0xEE, xor & 0xFF, 0x77, 0x23, 0x1B, 0x7A, 0xB3)
        self.jr(0x20, lbl)

    def done(self):
        for at, n in self.fix:
            d = self.labels[n] - (self.org + at + 1)
            assert -128 <= d < 128, (n, d)
            self.b[at] = d & 0xFF
        return bytes(self.b)


CLUT = [0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x08, 0x19, 0x2A, 0x3B, 0x4C, 0x5D, 0x6E, 0x7F]


def setup(a, vmpr, border=0x05, line=0xFF, clut=CLUT):
    a.emit(0xF3)
    a.out_n(0xFA, 0x20)
    a.out_n(0xFB, 0x02)
    for i, c in enumerate(clut):
        a.out_c(i, 0xF8, c)
    a.out_n(0xF9, line)
    a.out_n(0xFE, border)
    a.out_n(0xFC, vmpr)


def screen(mode, xor=0x5A, flash=True):
    a = Asm()
    if mode >= 3:
        setup(a, ((mode - 1) << 5) | 0x00)
        a.fill(0x0000, 0x6000, xor)
    else:
        setup(a, ((mode - 1) << 5) | 0x01)
        a.fill(0x4000, 0x3800 if mode == 2 else 0x1B00, xor)
        if not flash:
            attr, n = (0x6000, 0x1800) if mode == 2 else (0x5800, 0x300)
            a.ld_hl(attr)
            a.ld_de(n)
            a.label("nf")
            a.emit(0x7E, 0xE6, 0x7F, 0x77, 0x23, 0x1B, 0x7A, 0xB3)
            a.jr(0x20, "nf")
    a.label("spin")
    a.jr(0x18, "spin")
    return a.done()


def mode4_hmpr_clut(hmpr):
    a = Asm()
    setup(a, (2 << 5) | 0x00)
    a.out_n(0xFB, 0x02 | hmpr)
    a.fill(0x0000, 0x6000, 0x33)
    a.label("spin")
    a.jr(0x18, "spin")
    return a.done()


def border_soff(mode):
    a = Asm()
    setup(a, ((mode - 1) << 5) | (0x01 if mode < 3 else 0), border=0x80 | 0x23)
    a.fill(0x0000 if mode >= 3 else 0x4000, 0x6000 if mode >= 3 else 0x1B00, 0x0F)
    a.label("spin")
    a.jr(0x18, "spin")
    return a.done()


def probe(mode, soff=False, line=100):
    a = Asm()
    setup(a, ((mode - 1) << 5) | (0x01 if mode < 3 else 0), border=0x83 if soff else 0x03, line=line)
    if mode >= 3:
        a.fill(0x0000, 0x6000, 0x3C)
    else:
        a.fill(0x4000, 0x3800, 0x3C)
    a.ld_de(5000)
    a.label("loop")
    a.ld_bc(0x00F9)
    a.emit(0xED, 0x78)
    a.ld_bc(0x01F8)
    a.emit(0xED, 0x78)
    a.ld_bc(0x00F8)
    a.emit(0xED, 0x78)
    a.ld_bc(0x00FE)
    a.emit(0xED, 0x78)
    a.ld_hl(0x4000 + (len(a.b) & 0xFF))
    a.emit(0x7E, 0x77)
    a.ld_hl(0x8000)
    a.emit(0x7E)
    a.emit(0x1B, 0x7A, 0xB3)
    a.jr(0x20, "loop")
    a.label("spin")
    a.jr(0x18, "spin")
    return a.done()


def raster(mode):
    a = Asm()
    setup(a, ((mode - 1) << 5) | (0x01 if mode < 3 else 0))
    a.fill(0x0000 if mode >= 3 else 0x4000, 0x6000 if mode >= 3 else 0x1B00, 0x96)
    a.emit(0xAF)
    a.label("loop")
    a.emit(0xD3, 0xFE, 0x3C, 0xE6, 0x07)
    a.ld_bc(0x05F8)
    a.emit(0xED, 0x79)
    a.jr(0x18, "loop")
    return a.done()


def beeper():
    a = Asm()
    setup(a, 0x60)
    a.ld_de(3000)
    a.ld_hl(0x0000)
    a.label("loop")
    a.emit(0x7D, 0xEE, 0x10, 0x6F, 0xD3, 0xFE)
    a.ld_bc(0x00FE)
    a.emit(0xED, 0x60)
    a.emit(0x7A, 0xE6, 0x0F, 0x3C, 0x47)
    a.label("dly")
    a.jr(0x10, "dly")
    a.emit(0x1B, 0x7A, 0xB3)
    a.jr(0x20, "loop")
    a.label("spin")
    a.jr(0x18, "spin")
    return a.done()


def progs():
    out = {}
    for m in range(1, 5):
        out[f"mode{m}"] = lambda m=m: screen(m)
        out[f"mode{m}_noflash"] = lambda m=m: screen(m, xor=0xA5, flash=False) if m < 3 else screen(m, xor=0xA5)
        out[f"probe_mode{m}"] = lambda m=m: probe(m)
    out["mode4_hmpr_clut"] = lambda: mode4_hmpr_clut(0x60)
    out["mode3_hmpr_clut"] = lambda: mode4_hmpr_clut(0x40)
    out["mode4_soff"] = lambda: border_soff(4)
    out["mode1_soff"] = lambda: border_soff(1)
    out["probe_mode4_soff"] = lambda: probe(4, soff=True)
    out["probe_mode1_line0"] = lambda: probe(1, line=0)
    out["probe_mode2_line191"] = lambda: probe(2, line=191)
    out["raster_mode4"] = lambda: raster(4)
    out["raster_mode1"] = lambda: raster(1)
    out["beeper"] = beeper
    return out


def main():
    d = sys.argv[1]
    os.makedirs(d, exist_ok=True)
    all_ = progs()
    names = sys.argv[2:] or list(all_)
    for n in names:
        with open(os.path.join(d, n + ".bin"), "wb") as f:
            f.write(all_[n]())
    print(" ".join(names))


if __name__ == "__main__":
    main()
