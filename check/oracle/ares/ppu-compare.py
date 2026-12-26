#!/usr/bin/env python3
"""SPDX-License-Identifier: MIT

Compares relift's 2C02/2C07 PPU (runtime/guests/nes/ppu.c) with ares on scripted register writes.

Usage: ppu-compare.py --ares FILE --relift FILE [--frames N] [--random-scripts N] [--seed N] [--work DIR]

FILE for --ares is ppu-step (check/oracle/ares/build-step.sh), for --relift the
nes_ppu_script binary (make -C runtime BUILD=... build/.../nes_ppu_script). Scripted
cases load CHR RAM, nametables, palette and OAM through the registers, then run with
rendering on and off, mid-frame scroll and mask writes, sprite 0 hit and overflow
setups, mirroring changes and register reads, on NTSC and PAL, for at least --frames
frames each; random register scripts follow. Every frame's palette-index framebuffer
hash, every CPU cycle's NMI line and A12 rise count, and every register read value
must be identical. Prints frames, reads and CPU cycles compared and the mismatches;
exits 1 on any mismatch or when fewer than --frames frames ran per region.
"""
import argparse
import os
import random
import subprocess
import sys

CYCLES_PER_FRAME = {"ntsc": 29781, "pal": 33247}


def w(t, a, v):
    return f"{t} w {a:x} {v:x}"


def r(t, a):
    return f"{t} r {a:x}"


class Script:
    def __init__(self):
        self.ev = []
        self.t = 0

    def at(self, t):
        self.t = max(self.t, t)
        return self.t

    def wr(self, a, v, gap=3):
        self.t += gap
        self.ev.append(w(self.t, a, v))

    def rd(self, a, gap=3):
        self.t += gap
        self.ev.append(r(self.t, a))

    def raw(self, line):
        self.ev.append(line)

    def addr(self, a):
        self.rd(0x2002)
        self.wr(0x2006, a >> 8)
        self.wr(0x2006, a & 0xFF)

    def fill(self, a, data):
        self.addr(a)
        for b in data:
            self.wr(0x2007, b, 4)

    def wait_to(self, t):
        self.t = max(self.t, t)

    def end(self, t):
        self.ev.append(f"{max(t, self.t)} end")
        return "\n".join(self.ev) + "\n"


def tile_pattern(rng, n):
    return bytes(rng.randrange(256) for _ in range(16 * n))


def setup(s, rng, sprites=True):
    s.raw("c 0 " + tile_pattern(rng, 512).hex())
    s.wr(0x2000, 0)
    s.wr(0x2001, 0)
    s.fill(0x3F00, [rng.randrange(64) for _ in range(32)])
    s.fill(0x2000, [rng.randrange(256) for _ in range(1024)])
    s.fill(0x2400, [rng.randrange(256) for _ in range(1024)])
    s.fill(0x2800, [rng.randrange(256) for _ in range(256)])
    s.wr(0x2003, 0)
    if sprites:
        for i in range(256):
            s.wr(0x2004, rng.randrange(256) if i % 4 else rng.randrange(0, 200), 3)


def sprite_zero_case(s, rng, ntsc=True):
    s.raw("c 0 " + bytes([0xFF] * 16 + [0x80] * 8 + [0x00] * 8).hex())
    s.raw("c 1000 " + bytes([0x00] * 8 + [0x00] * 8).hex())
    s.wr(0x2000, 0)
    s.wr(0x2001, 0)
    s.fill(0x3F00, [0x0F, 1, 2, 3, 0x0F, 4, 5, 6, 0x0F, 7, 8, 9, 0x0F, 10, 11, 12, 0x0F, 0x16, 0x27, 0x18, 0x0F, 0x30, 0x2A, 0x1A, 0, 0, 0, 0, 0, 0, 0, 0])
    s.fill(0x2000, [1] * 960)
    s.wr(0x2003, 0)
    for i in range(64):
        s.wr(0x2004, 0x20 + 8 * (i % 4) if i < 8 else 0xF0, 3)
        s.wr(0x2004, 0, 3)
        s.wr(0x2004, 0, 3)
        s.wr(0x2004, 0x40 + 8 * i if i < 8 else 0, 3)


def frame_cycles(pal):
    return CYCLES_PER_FRAME["pal" if pal else "ntsc"]


def fixed_scripts(pal, frames):
    out = []
    fc = frame_cycles(pal)

    s = Script()
    rng = random.Random(11)
    setup(s, rng)
    s.wr(0x2000, 0x90)
    s.wr(0x2001, 0x1E)
    s.wait_to(fc * 2)
    for f in range(frames):
        base = fc * (f + 2)
        s.wait_to(base + 2000)
        s.rd(0x2002)
        s.wr(0x2005, rng.randrange(256))
        s.wr(0x2005, rng.randrange(240))
        s.wr(0x2000, 0x90 | rng.randrange(4))
        s.wait_to(base + 12000 + rng.randrange(3000))
        s.wr(0x2005, rng.randrange(256))
        s.wr(0x2006, rng.randrange(0x20))
        s.wr(0x2006, rng.randrange(256))
        s.wait_to(base + 20000)
        s.rd(0x2004)
        s.rd(0x2002)
    out.append(("scroll-mid-frame", s.end(fc * (frames + 3))))

    s = Script()
    rng = random.Random(12)
    setup(s, rng)
    s.wr(0x2000, 0x80)
    s.wr(0x2001, 0x1E)
    for f in range(frames):
        base = fc * (f + 2)
        s.wait_to(base)
        s.wr(0x2001, 0x1E if f % 3 else 0x00)
        s.wait_to(base + 5000 + rng.randrange(4000))
        s.wr(0x2001, rng.choice([0x00, 0x08, 0x10, 0x18, 0x1E, 0x1F, 0xFE, 0xE0]))
        s.wait_to(base + 25000)
        for _ in range(4):
            s.rd(0x2002, 5)
            s.rd(0x2004, 5)
            s.rd(0x2007, 5)
    out.append(("mask-toggle", s.end(fc * (frames + 3))))

    s = Script()
    rng = random.Random(13)
    sprite_zero_case(s, rng)
    s.wr(0x2000, 0x80)
    s.wr(0x2001, 0x1E)
    for f in range(frames):
        base = fc * (f + 2)
        s.wait_to(base + 10)
        s.wr(0x2005, f % 7)
        s.wr(0x2005, 0)
        s.wait_to(base + 2200)
        for k in range(30):
            s.rd(0x2002, 150)
    out.append(("sprite-zero-hit", s.end(fc * (frames + 3))))

    s = Script()
    rng = random.Random(14)
    s.raw("c 0 " + tile_pattern(rng, 512).hex())
    s.wr(0x2000, 0)
    s.wr(0x2001, 0)
    s.fill(0x3F00, [rng.randrange(64) for _ in range(32)])
    s.wr(0x2003, 0)
    for i in range(64):
        s.wr(0x2004, 0x30 if i < 12 + (frames % 5) else 0xF0, 3)
        s.wr(0x2004, i, 3)
        s.wr(0x2004, rng.randrange(256), 3)
        s.wr(0x2004, i * 4, 3)
    s.wr(0x2001, 0x1E)
    for f in range(frames):
        base = fc * (f + 2)
        s.wait_to(base + 4500)
        for k in range(100):
            s.rd(0x2002, 70)
        s.wr(0x2003, rng.randrange(256))
        s.wr(0x2001, rng.choice([0x1E, 0x18, 0x10, 0x08]))
    out.append(("sprite-overflow", s.end(fc * (frames + 3))))

    s = Script()
    rng = random.Random(15)
    setup(s, rng)
    s.wr(0x2000, 0x80)
    s.wr(0x2001, 0x1E)
    for f in range(frames):
        base = fc * (f + 2)
        s.wait_to(base + 300)
        s.raw(f"{s.t} m {f % 4}")
        s.wait_to(base + 15000)
        s.addr(rng.choice([0x2000, 0x2400, 0x2800, 0x2C00]) + rng.randrange(0x3C0))
        s.rd(0x2007)
        s.rd(0x2007)
        s.rd(0x2007)
        s.wr(0x2007, rng.randrange(256))
        s.wr(0x2000, 0x84 if f % 2 else 0x80)
    out.append(("mirroring-ppudata", s.end(fc * (frames + 3))))

    s = Script()
    rng = random.Random(16)
    setup(s, rng)
    s.wr(0x2000, 0xA8)
    s.wr(0x2001, 0xFE)
    s.wait_to(fc)
    for f in range(frames):
        base = fc * (f + 1)
        s.wait_to(base + 1)
        for k in range(40):
            s.wr(rng.choice([0x2005, 0x2006, 0x2000, 0x2001, 0x2003]), rng.randrange(256), 700 + rng.randrange(400))
        for k in range(8):
            s.rd(rng.choice([0x2002, 0x2004, 0x2007, 0x2000, 0x2005]), 40)
        s.raw(f"{s.t + 3} o {rng.randrange(256)}")
    out.append(("mid-line-writes", s.end(fc * (frames + 2))))
    return out


def vbl_script(pal, frames):
    fc = frame_cycles(pal)
    s = Script()
    s.wr(0x2000, 0x80)
    s.wr(0x2001, 0x00)
    for f in range(frames):
        for off in range(0, 40):
            base = fc * (f + 1) + 27000 + off if not pal else fc * (f + 1) + 27400 + off
            s.wait_to(base)
            s.rd(0x2002, 0)
            s.rd(0x2002, 1)
    for f in range(frames):
        base = fc * (frames + f + 2)
        s.wait_to(base + 27390)
        s.wr(0x2000, 0x00)
        s.wr(0x2000, 0x80)
        s.rd(0x2002, 0)
    return ("vblank-race", s.end(fc * (2 * frames + 4)))


def odd_frame_script(pal, frames):
    fc = frame_cycles(pal)
    s = Script()
    rng = random.Random(17)
    setup(s, rng, sprites=False)
    s.wr(0x2000, 0x80)
    s.wr(0x2001, 0x1E)
    for f in range(frames):
        s.wait_to(fc * (f + 2))
        if f % 6 == 3:
            s.wr(0x2001, 0)
        if f % 6 == 5:
            s.wr(0x2001, 0x08)
        s.rd(0x2002, 0)
    return ("odd-frame", s.end(fc * (frames + 3)))


def random_script(rng, frames, pal):
    fc = frame_cycles(pal)
    s = Script()
    setup(s, rng, sprites=rng.random() < 0.7)
    s.wr(0x2000, rng.choice([0x80, 0x00, 0x90, 0xB0]))
    s.wr(0x2001, rng.choice([0x1E, 0x18, 0x08, 0x10, 0x00]))
    end = fc * frames
    regs = [0x2000, 0x2001, 0x2003, 0x2004, 0x2005, 0x2006, 0x2007]
    while s.t < end:
        s.t += rng.choice([1, 2, 5, 30, 113, 500, 2000, 9000])
        x = rng.random()
        if x < 0.25:
            s.ev.append(r(s.t, rng.choice([0x2002, 0x2004, 0x2007, 0x2000, 0x2001, 0x2003, 0x2005, 0x2006]) + 8 * rng.randrange(4)))
        elif x < 0.30:
            s.ev.append(f"{s.t} o {rng.randrange(256)}")
        elif x < 0.32:
            s.ev.append(f"{s.t} m {rng.randrange(4)}")
        elif x < 0.40:
            s.ev.append(w(s.t, 0x2001, rng.choice([0x1E, 0x18, 0x08, 0x10, 0x00, rng.randrange(256)])))
        elif x < 0.45:
            s.ev.append(w(s.t, 0x2000, rng.randrange(256)))
        else:
            s.ev.append(w(s.t, rng.choice(regs) + 8 * rng.randrange(4), rng.randrange(256)))
    return s.end(end)


def run(binary, script, pal, out):
    with open(out, "w") as f:
        subprocess.run([binary] + (["--pal"] if pal else []), input=script, text=True, stdout=f, check=True)


def compare(pa, pr):
    cycles = frames = reads = bad = 0
    first = None
    with open(pa) as fa, open(pr) as fr:
        n = 0
        for la, lr in zip(fa, fr):
            n += 1
            if la[0] == "F":
                frames += 1
            elif la[0] == "R":
                reads += 1
            else:
                cycles += 1
            if la != lr:
                bad += 1
                if first is None:
                    first = (n, la.strip(), lr.strip())
        if fa.read() or fr.read():
            bad += 1
            if first is None:
                first = (n, "length differs", "length differs")
    return cycles, frames, reads, bad, first


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--ares", required=True)
    ap.add_argument("--relift", required=True)
    ap.add_argument("--frames", type=int, default=60)
    ap.add_argument("--random-scripts", type=int, default=12)
    ap.add_argument("--random-frames", type=int, default=12)
    ap.add_argument("--seed", type=int, default=7)
    ap.add_argument("--work", default=os.environ.get("TMPDIR", "."))
    a = ap.parse_args()
    rng = random.Random(a.seed)
    tot = {"cycles": 0, "frames": 0, "reads": 0, "bad": 0}
    per_region = {}
    for pal in (False, True):
        label = "pal" if pal else "ntsc"
        cases = fixed_scripts(pal, a.frames)
        cases.append(vbl_script(pal, 40))
        cases.append(odd_frame_script(pal, a.frames))
        cases += [(f"random{i}", random_script(rng, a.random_frames, pal)) for i in range(a.random_scripts)]
        for name, script in cases:
            pa = os.path.join(a.work, "ppu-ares.out")
            pr = os.path.join(a.work, "ppu-relift.out")
            run(a.ares, script, pal, pa)
            run(a.relift, script, pal, pr)
            cycles, frames, reads, bad, first = compare(pa, pr)
            tot["cycles"] += cycles
            tot["frames"] += frames
            tot["reads"] += reads
            tot["bad"] += bad
            per_region[label] = per_region.get(label, 0) + frames
            print(f"{label} {name}: {frames} frames {reads} reads {cycles} cycles {bad} mismatches", flush=True)
            if bad:
                print(f"  first at line {first[0]}: ares {first[1]} relift {first[2]}")
                with open(os.path.join(a.work, f"ppu-fail-{label}-{name}.script"), "w") as f:
                    f.write(script)
    print(f"frames compared: {tot['frames']}")
    print(f"reads compared: {tot['reads']}")
    print(f"cpu cycles compared: {tot['cycles']}")
    print(f"mismatches: {tot['bad']}")
    short = any(n < a.frames for n in per_region.values())
    if tot["bad"] or short:
        sys.exit(1)


main()
