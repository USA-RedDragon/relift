"""Writes four small Mega Drive programs that drive the VDP, for comparing
relift's VDP with the oracle (see README.md, "VDP replay"). They are relift's
own (MIT), built from the hand-encoded 68000 instructions below, so no
assembler is needed.

vdp-a.md  H40: patterns, palette and the sprite table by 68000 DMA (the sprite
          table from work RAM every frame), planes A and B, a window band,
          full-screen scroll and colour cycling from the V interrupt.
vdp-b.md  H32 with shadow/highlight, per-line scroll, an H interrupt every 8
          lines that rewrites a colour and reads the H/V counter, sprites.
vdp-c.md  H40 with column vertical scroll and a right-hand window, a VRAM
          fill and a VRAM copy every frame (polling the DMA busy flag), DMA to
          VSRAM, and the display switched off for 32 of every 64 frames.
vdp-d.md  a PAL console in V30: H40 planes, a lower window band, H
          interrupts and sprites.

Usage: md-vdp-roms.py OUTDIR
"""

import struct
import sys
from pathlib import Path

CTRL = 0xC00004
DATA = 0xC00000
RAM_SPRITES = 0xFF0000
RAM_FRAME = 0xFF1000
RAM_HCOUNT = 0xFF1002


def vram_w(a, dma=False):
    return 0x40000000 | (a & 0x3FFF) << 16 | a >> 14 | (0x80 if dma else 0)


def cram_w(a, dma=False):
    return 0xC0000000 | (a & 0x7F) << 16 | (0x80 if dma else 0)


def vsram_w(a, dma=False):
    return 0x40000010 | (a & 0x7F) << 16 | (0x80 if dma else 0)


class Asm:
    """Emits 68000 words at increasing ROM addresses, with labels and branch fixups."""

    def __init__(self, base):
        self.base = base
        self.words = []
        self.labels = {}
        self.fix = []

    def here(self):
        return self.base + 2 * len(self.words)

    def w(self, *ws):
        for x in ws:
            self.words.append(x & 0xFFFF)

    def l(self, x):
        self.w(x >> 16, x)

    def label(self, name):
        self.labels[name] = self.here()

    def branch(self, op, name):
        self.w(op)
        self.fix.append((len(self.words), name, "rel"))
        self.w(0)

    def abs_label(self, op, name):
        self.w(op)
        self.fix.append((len(self.words), name, "abs"))
        self.w(0, 0)

    def done(self):
        for i, name, kind in self.fix:
            target = self.labels[name]
            if kind == "rel":
                self.words[i] = (target - (self.base + 2 * i)) & 0xFFFF
            else:
                self.words[i] = target >> 16
                self.words[i + 1] = target & 0xFFFF
        return b"".join(struct.pack(">H", x) for x in self.words)

    def reg(self, r, v):
        self.w(0x30BC, 0x8000 | r << 8 | v)

    def ctrl_l(self, v):
        self.w(0x20BC)
        self.l(v)

    def data_w(self, v):
        self.w(0x32BC, v)

    def dma(self, src, words):
        self.reg(0x13, words & 0xFF)
        self.reg(0x14, words >> 8 & 0xFF)
        self.reg(0x15, src >> 1 & 0xFF)
        self.reg(0x16, src >> 9 & 0xFF)
        self.reg(0x17, src >> 17 & 0x7F)

    def wait_dma(self, name):
        self.label(name)
        self.w(0x3010, 0x0240, 0x0002)
        self.branch(0x6600, name)


def patterns():
    out = []
    for t in range(32):
        for y in range(8):
            row = 0
            for x in range(8):
                c = (x * (t % 5 + 1) + y * (t // 5 + 1) + t) % 16
                if t % 4 == 3 and (x + y) % 3 == 0:
                    c = 0
                row = row << 4 | c
            out.append(row >> 16)
            out.append(row & 0xFFFF)
    return out


def palette():
    out = []
    for i in range(64):
        r, g, b = (i * 3) % 8, (i * 5 + 2) % 8, (i * 7 + 1) % 8
        out.append(b << 9 | g << 5 | r << 1)
    return out


def sprite_table(n, size_of):
    out = []
    for i in range(n):
        yoff = (i * 11) & 0x7F
        size = size_of(i)
        link = i + 1 if i + 1 < n else 0
        attr = (i % 2) << 15 | (i % 4) << 13 | (i % 3 == 0) << 11 | (8 + i % 16)
        xoff = (i * 9) & 0x1FF
        out += [yoff, size << 8 | link, attr, xoff]
    return out


def fill_table(a, vram, count, step, mask):
    """Fills count words of VRAM from vram with d0 += step, writing d0 & mask."""
    a.ctrl_l(vram_w(vram))
    a.w(0x7000)
    a.w(0x323C, count - 1)
    loop = "fill%x" % vram
    a.label(loop)
    a.w(0x3400, 0x0242, mask)
    a.w(0x3282)
    a.w(0x0640, step)
    a.branch(0x51C9, loop)


def header(rom, name, region):
    rom[0x100:0x110] = b"SEGA MEGA DRIVE "
    title = name.encode().ljust(48)
    rom[0x120:0x150] = title
    rom[0x150:0x180] = title
    rom[0x180:0x18E] = b"GM 00000000-00"
    rom[0x1A0:0x1A8] = struct.pack(">II", 0, len(rom) - 1)
    rom[0x1A8:0x1B0] = struct.pack(">II", 0xFF0000, 0xFFFFFF)
    rom[0x1F0:0x200] = region.ljust(16)


def build(name, wide, regs, hint, init_extra, vint_extra, sprites_n, size_of, region=b"JUE", v30=False):
    a = Asm(0x200)
    a.w(0x46FC, 0x2700)
    a.w(0x41F9)
    a.l(CTRL)
    a.w(0x43F9)
    a.l(DATA)
    for r, v in [(0, 0x14 if hint else 0x04), (1, 0x14), (2, 0x30), (4, 0x07), (5, 0x7C), (0x0D, 0x3F), (0x0F, 2), (0x10, 0x01), (7, 0x00), (0x0A, 7)]:
        a.reg(r, v)
    for r, v in regs:
        a.reg(r, v)
    a.reg(0x0C, (0x81 if wide else 0x00) | dict(regs).get(0x0C, 0))
    patlabel = "patterns"
    pal_label = "palette"
    a.reg(0x13, 0)
    a.reg(0x14, 2)
    a.w(0x30BC)
    a.fix.append((len(a.words), patlabel, "dma15"))
    a.w(0)
    a.w(0x30BC)
    a.fix.append((len(a.words), patlabel, "dma16"))
    a.w(0)
    a.w(0x30BC)
    a.fix.append((len(a.words), patlabel, "dma17"))
    a.w(0)
    a.ctrl_l(vram_w(0x0000, True))
    a.reg(0x13, 64)
    a.reg(0x14, 0)
    for k in ("dma15", "dma16", "dma17"):
        a.w(0x30BC)
        a.fix.append((len(a.words), pal_label, k))
        a.w(0)
    a.ctrl_l(cram_w(0, True))
    fill_table(a, 0xC000, 2048, 0x1803, 0xF80F | 0x0010)
    fill_table(a, 0xE000, 2048, 0x2805, 0xF80F | 0x0010)
    fill_table(a, 0xB000, 2048, 0x6007, 0xF80F | 0x0010)
    init_extra(a)
    a.reg(1, 0x7C if v30 else 0x74)
    a.w(0x46FC, 0x2000)
    a.label("idle")
    a.w(0x4E72, 0x2000)
    a.branch(0x6000, "idle")

    a.label("vint")
    a.w(0x5279)
    a.l(RAM_FRAME)
    a.w(0x3A39)
    a.l(RAM_FRAME)
    a.w(0x3010)
    a.ctrl_l(vram_w(0xFC00))
    a.w(0x3005, 0x3280, 0xD040, 0x3280)
    a.ctrl_l(vsram_w(0))
    a.w(0x3005, 0xE248, 0x3280)
    a.ctrl_l(cram_w(2))
    a.w(0x3005, 0x3280)
    a.w(0x45F9)
    a.l(RAM_SPRITES)
    a.abs_label(0x47F9, "sprites")
    a.w(0x323C, sprites_n - 1)
    a.label("spr")
    a.w(0x3005, 0xD05B, 0x0240, 0x007F, 0x0640, 0x00A0, 0x34C0)
    a.w(0x34DB, 0x34DB)
    a.w(0x3005, 0xD040, 0xD05B, 0x0240, 0x01FF, 0x34C0)
    a.w(0x5645)
    a.branch(0x51C9, "spr")
    a.dma(RAM_SPRITES, sprites_n * 4)
    a.ctrl_l(vram_w(0xF800, True))
    vint_extra(a)
    a.w(0x4E73)

    a.label("hint")
    if hint:
        a.ctrl_l(cram_w(0))
        a.w(0x3039)
        a.l(RAM_HCOUNT)
        a.w(0x0640, 0x0222, 0x33C0)
        a.l(RAM_HCOUNT)
        a.w(0x3280)
        a.w(0x3039)
        a.l(0xC00008)
        a.ctrl_l(cram_w(0x22))
        a.w(0x3280)
    a.w(0x4E73)
    a.label("other")
    a.w(0x4E73)

    a.label("patterns")
    a.w(*patterns())
    a.label("palette")
    a.w(*palette())
    a.label("sprites")
    a.w(*sprite_table(sprites_n, size_of))
    a.label("hscroll")
    a.w(*[(y * y // 7) & 0x3FF for y in range(512)])

    fixed = []
    for i, n, kind in a.fix:
        if kind.startswith("dma"):
            t = a.labels[n]
            v = {"dma15": 0x9500 | (t >> 1 & 0xFF), "dma16": 0x9600 | (t >> 9 & 0xFF), "dma17": 0x9700 | (t >> 17 & 0x7F)}[kind]
            a.words[i] = v
        else:
            fixed.append((i, n, kind))
    a.fix = fixed
    code = a.done()
    rom = bytearray(0x20000)
    vec = [0x00FFFF00, 0x200] + [a.labels["other"]] * 62
    vec[28] = a.labels["hint"]
    vec[30] = a.labels["vint"]
    rom[0:256] = b"".join(struct.pack(">I", x) for x in vec)
    header(rom, name, region)
    rom[0x200:0x200 + len(code)] = code
    return bytes(rom)


def init_none(a):
    pass


def init_b(a):
    a.reg(0x0B, 0x03)
    a.reg(0x13, 0xC0)
    a.reg(0x14, 1)
    for k in ("dma15", "dma16", "dma17"):
        a.w(0x30BC)
        a.fix.append((len(a.words), "hscroll", k))
        a.w(0)
    a.ctrl_l(vram_w(0xFC00, True))


def init_c(a):
    a.reg(0x0B, 0x04)
    a.reg(0x11, 0x8A)
    a.ctrl_l(vsram_w(0))
    a.w(0x7000, 0x323C, 39)
    a.label("vs")
    a.w(0x3280, 0x0640, 0x0013)
    a.branch(0x51C9, "vs")


def vint_a(a):
    pass


def vint_b(a):
    a.w(0x33FC, 0)
    a.l(RAM_HCOUNT)


def vint_c(a):
    a.w(0x3005, 0x0240, 0x0020)
    a.branch(0x6700, "on")
    a.reg(1, 0x34)
    a.branch(0x6000, "fill")
    a.label("on")
    a.reg(1, 0x74)
    a.label("fill")
    a.reg(0x0F, 1)
    a.reg(0x13, 0x40)
    a.reg(0x14, 0)
    a.reg(0x17, 0x80)
    a.ctrl_l(vram_w(0x0300, True))
    a.w(0x3285)
    a.wait_dma("wf")
    a.reg(0x13, 0x80)
    a.reg(0x14, 0)
    a.reg(0x15, 0x00)
    a.reg(0x16, 0x01)
    a.reg(0x17, 0xC0)
    a.ctrl_l((0x0400 & 0x3FFF) << 16 | 0x0400 >> 14 | 0xC0)
    a.wait_dma("wc")
    a.reg(0x0F, 2)
    a.dma(RAM_SPRITES, 20)
    a.ctrl_l(vsram_w(0x10, True))


def main():
    out = Path(sys.argv[1])
    out.mkdir(parents=True, exist_ok=True)
    roms = {
        "vdp-a.md": build("RELIFT VDP A", True, [(3, 0x2C), (0x12, 0x04)], False, init_none, vint_a, 40, lambda i: i % 16),
        "vdp-b.md": build("RELIFT VDP B", False, [(0x0C, 0x08), (3, 0x2C)], True, init_b, vint_b, 24, lambda i: (i * 5) % 16),
        "vdp-c.md": build("RELIFT VDP C", True, [(3, 0x2C)], False, init_c, vint_c, 30, lambda i: (i * 3) % 16),
        "vdp-d.md": build("RELIFT VDP D", True, [(3, 0x2C), (0x12, 0x84)], True, init_none, vint_b, 40, lambda i: i % 16, b"E", True),
    }
    for name, data in roms.items():
        (out / name).write_bytes(data)
        print(out / name)


if __name__ == "__main__":
    main()
