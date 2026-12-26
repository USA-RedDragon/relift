#!/usr/bin/env python3
"""SPDX-License-Identifier: MIT

Compares relift's cartridge boards (runtime/guests/nes/board_*.c, cart.c) with ares on scripted bus traffic.

Usage: mapper-compare.py --ares FILE --relift FILE [--boards LIST] [--random-scripts N] [--seed N] [--work DIR]

FILE for --ares is mapper-step (check/oracle/ares/build-step.sh), for --relift the
nes_mapper_script binary (make -C runtime BUILD=... build/.../nes_mapper_script). Each board
runs through the same script on both sides: CPU writes and reads in $4020-$FFFF at given cycles,
PPU address bus events (background fetches at $0xxx with sprite fetches at $1xxx and the
reverse, with the nametable fetches between them) and PPU reads and writes. After every event
the line holds the CPU read value, the PRG offset behind each 8 KiB CPU window, the CHR offset
behind each 1 KiB PPU window, the nametable pages and the IRQ line; IRQ edges are lines of their
own. All lines must be identical. Prints events compared and mismatches per board; exits 1 on
any mismatch.
"""
import argparse
from itertools import zip_longest
import os
import random
import subprocess
import sys

K = 1024


class Script:
    def __init__(self, cfg):
        self.ev = [cfg]
        self.t = 0
        self.mmc6 = cfg.startswith("cfg 4 1 ")

    def gap(self, lo=1, hi=40):
        self.t += random.randint(lo, hi)

    def w(self, a, v, gap=None):
        self.t += gap if gap is not None else random.randint(1, 30)
        self.ev.append(f"{self.t} w {a:x} {v:x}")

    def r(self, a, gap=None):
        self.t += gap if gap is not None else random.randint(1, 30)
        self.ev.append(f"{self.t} r {a:x}")

    def a(self, a, gap=1):
        self.t += gap
        self.ev.append(f"{self.t} {'pr' if self.mmc6 else 'a'} {a:x}")

    def pr(self, a, gap=1):
        self.t += gap
        self.ev.append(f"{self.t} pr {a:x}")

    def pw(self, a, v, gap=1):
        self.t += gap
        self.ev.append(f"{self.t} pw {a:x} {v:x}")

    def text(self):
        return "\n".join(self.ev + [f"{self.t + 10} end"]) + "\n"


def cfg(mapper, sub, prg, chr_rom, chr_ram, prg_ram, mirror, seed):
    return f"cfg {mapper} {sub} {prg} {chr_rom} {chr_ram} {prg_ram} {mirror} {seed}"


def probe(s, n=2):
    for _ in range(n):
        s.r(random.choice([0x4020, 0x5fff, 0x6000, 0x6123, 0x7fff, 0x8000, 0x9abc, 0xbfff, 0xc000, 0xdead, 0xffff, 0xfffc]))
    s.pr(random.randrange(0x2000))
    s.pr(0x2000 + random.randrange(0x1000))


def full_probe(s):
    for a in (0x4020, 0x5fff, 0x6000, 0x7fff, 0x8000, 0xa000, 0xc000, 0xe000, 0xffff):
        s.r(a, 1)
    for a in range(0, 0x2000, 0x400):
        s.pr(a + 5, 1)
    for a in (0x2000, 0x2400, 0x2800, 0x2c00):
        s.pr(a + 7, 1)


def ppu_traffic(s, n=10):
    for _ in range(n):
        s.a(random.choice([0x0000, 0x0fff, 0x1000, 0x1fff, 0x2000, 0x2fff, 0x3000]) | random.randrange(0x100))


def double_write(s, a, v):
    s.w(a, v, random.choice([1, 2, 3, 10]))
    if random.random() < 0.5:
        s.w(a, v ^ random.choice([0, 0x80, 0xff]), random.choice([1, 2, 3, 5]))



def simple_board(mapper, sub, prg, chr_rom, chr_ram, prg_ram, mirror, seed, n):
    s = Script(cfg(mapper, sub, prg, chr_rom, chr_ram, prg_ram, mirror, seed))
    full_probe(s)
    for v in list(range(256)):
        s.w(0x8000 + random.randrange(0x8000), v)
        full_probe(s)
    for _ in range(n):
        double_write(s, 0x8000 + random.randrange(0x8000), random.randrange(256))
        probe(s, 3)
        s.w(0x6000 + random.randrange(0x2000), random.randrange(256))
        s.r(0x6000 + random.randrange(0x2000))
        s.w(0x4020 + random.randrange(0x1fe0), random.randrange(256))
        ppu_traffic(s, 3)
        if chr_ram:
            s.pw(random.randrange(0x2000), random.randrange(256))
            s.pr(random.randrange(0x2000))
        s.pw(0x2000 + random.randrange(0x1000), random.randrange(256))
    return s


def mmc1_write(s, a, v, gap=None, spacing=3):
    for i in range(5):
        s.w(a, (v >> i) & 1, spacing if i else (gap if gap is not None else random.randint(3, 20)))


def sxrom_script(prg, chr_rom, chr_ram, prg_ram, mirror, seed, n):
    s = Script(cfg(1, 0, prg, chr_rom, chr_ram, prg_ram, mirror, seed))
    full_probe(s)
    for reg in (0x8000, 0xa000, 0xc000, 0xe000):
        for v in range(32):
            mmc1_write(s, reg, v)
            full_probe(s)
    for _ in range(n):
        x = random.random()
        reg = random.choice([0x8000, 0xa000, 0xc000, 0xe000]) + random.randrange(0x2000)
        if x < 0.45:
            mmc1_write(s, reg, random.randrange(32), spacing=random.choice([1, 2, 3, 4]))
        elif x < 0.6:
            for i in range(random.randint(1, 8)):
                s.w(0x8000 + random.randrange(0x8000), random.randrange(256), random.choice([1, 1, 2, 3, 6]))
        elif x < 0.7:
            s.w(0x8000 + random.randrange(0x8000), 0x80 | random.randrange(128), random.choice([1, 2, 5]))
        elif x < 0.85:
            double_write(s, reg, random.randrange(256))
        else:
            s.w(0x6000 + random.randrange(0x2000), random.randrange(256))
            s.r(0x6000 + random.randrange(0x2000))
        probe(s, 2)
        ppu_traffic(s, 2)
        if chr_ram:
            s.pw(random.randrange(0x2000), random.randrange(256))
        s.pw(0x2000 + random.randrange(0x1000), random.randrange(256))
    return s


def a12_scanline(s, bg_hi, sprites_hi, cycles=114, rng=random):
    """One scanline of PPU address traffic starting now: 32 background tile fetches (two pattern
    fetches and two nametable fetches each), 8 sprite fetches (garbage nametable fetches and two
    pattern fetches each) and the two tail nametable fetches."""
    start = s.t
    bg = 0x1000 if bg_hi else 0
    sp = 0x1000 if sprites_hi else 0
    t = start
    ev = []
    for tile in range(32):
        t0 = start + tile * 2
        ev.append((t0, 0x2000 + tile))
        ev.append((t0, 0x23c0 + tile))
        ev.append((t0 + 1, bg + 0x10 * tile))
        ev.append((t0 + 1, bg + 0x10 * tile + 8))
    for sprite in range(8):
        t0 = start + 64 + sprite * 2
        ev.append((t0, 0x2000 + sprite))
        ev.append((t0, 0x2000 + sprite))
        ev.append((t0 + 1, sp + 0x10 * sprite))
        ev.append((t0 + 1, sp + 0x10 * sprite + 8))
    ev.append((start + 85, 0x2000))
    ev.append((start + 85, 0x2000))
    ev.sort(key=lambda e: e[0])
    for t, a in ev:
        s.t = max(s.t, t)
        s.ev.append(f"{s.t} {'pr' if s.mmc6 else 'a'} {a:x}")
    s.t = start + cycles


def mmc3_script(sub, prg, chr_rom, chr_ram, prg_ram, mirror, seed, n):
    s = Script(cfg(4, sub, prg, chr_rom, chr_ram, prg_ram, mirror, seed))
    full_probe(s)
    for sel in range(8):
        for v in (0, 1, 2, 3, 0x3f, 0x40, 0x7f, 0x80, 0xc0, 0xff, random.randrange(256), random.randrange(256)):
            s.w(0x8000 + random.choice([0, 2, 0x1000, 0x1ffe]), sel | (v & 0xc0), 4)
            s.w(0x8001 + random.choice([0, 2, 0x1000, 0x1ffe]), v, 4)
            full_probe(s)
    for v in range(256):
        s.w(0x8000, v, 4)
        s.w(0x8001, random.randrange(256), 4)
        s.w(0xa000, v, 4)
        s.w(0xa001, v, 4)
        s.w(0x6000 + random.randrange(0x2000), v)
        s.r(0x6000 + random.randrange(0x2000))
        full_probe(s)
    for _ in range(n):
        x = random.random()
        base = random.choice([0x8000, 0xa000, 0xc000, 0xe000])
        a = base + random.choice([0, 1]) + 2 * random.randrange(0x1000)
        if x < 0.3:
            s.w(a, random.randrange(256), random.choice([1, 2, 5, 20, 200]))
        elif x < 0.4:
            s.w(0x2006, random.choice([0x00, 0x10, 0x20, 0x3f, random.randrange(256)]), random.choice([1, 4, 30]))
        elif x < 0.5:
            double_write(s, a, random.randrange(256))
        elif x < 0.9:
            for _k in range(random.randint(1, 6)):
                a12_scanline(s, random.random() < 0.5, random.random() < 0.5, random.choice([100, 113, 114, 115, 341 // 3]))
                if random.random() < 0.3:
                    s.w(0x8000 + 2 * random.randrange(0x1000) + random.choice([0, 1]), random.randrange(256), 1)
        else:
            s.w(0x6000 + random.randrange(0x2000), random.randrange(256))
            s.r(0x6000 + random.randrange(0x2000))
        probe(s, 1)
        if chr_ram:
            s.pw(random.randrange(0x2000), random.randrange(256))
        s.pw(0x2000 + random.randrange(0x1000), random.randrange(256))
    return s


def mmc3_irq_script(sub, prg, chr_rom, mirror, seed, reload, order, pattern, scanlines=300, prg_ram=8192):
    s = Script(cfg(4, sub, prg, chr_rom, 0, prg_ram, mirror, seed))
    if sub == 1:
        s.w(0x8000, 0x20)
    s.w(0xa001, 0xf0 if sub == 1 else 0x80)
    s.w(0xe000, 0)
    steps = {
        "latch": lambda: s.w(0xc000, reload, 4),
        "reload": lambda: s.w(0xc001, 0, 4),
        "enable": lambda: s.w(0xe001, 0, 4),
        "disable": lambda: s.w(0xe000, 0, 4),
    }
    for name in order:
        steps[name]()
    bg_hi = pattern in ("bg1", "bg1sp0")
    sp_hi = pattern in ("sp1", "bg0sp1")
    if pattern == "toggle":
        for _ in range(scanlines):
            s.a(0x0000, 2)
            s.a(0x1000, random.randint(1, 8))
            s.a(0x0000, random.randint(1, 8))
            s.a(0x1000, random.randint(1, 8))
            s.gap(30, 120)
    else:
        for line in range(scanlines):
            a12_scanline(s, bg_hi, sp_hi)
            if line % 37 == 36:
                s.w(0xe000, 0, 3)
                s.r(0x8000, 3)
                s.w(0xe001, 0, 3)
            if line % 53 == 52:
                s.w(0xc001, 0, 3)
            if line % 71 == 70:
                s.w(0xc000, random.randrange(256), 3)
    s.w(0xe000, 0, 2)
    s.r(0x8000, 2)
    return s


BOARDS = {}


def board(name):
    def deco(f):
        BOARDS[name] = f
        return f
    return deco


@board("nrom")
def nrom_cases(n):
    out = []
    for i, (prg, chr_rom, chr_ram, prg_ram, mirror) in enumerate([(16 * K, 8 * K, 0, 0, 0), (32 * K, 8 * K, 0, 8 * K, 1), (32 * K, 0, 8 * K, 0, 1), (16 * K, 0, 8 * K, 2 * K, 0)]):
        s = Script(cfg(0, 0, prg, chr_rom, chr_ram, prg_ram, mirror, 40 + i))
        full_probe(s)
        for _ in range(n):
            s.w(0x4020 + random.randrange(0xbfe0), random.randrange(256))
            probe(s, 3)
            if chr_ram:
                s.pw(random.randrange(0x2000), random.randrange(256))
                s.pr(random.randrange(0x2000))
            ppu_traffic(s, 2)
        out.append((f"nrom{i}", s.text()))
    return out


@board("uxrom")
def uxrom_cases(n):
    out = []
    for mapper in (2, 94, 180):
        for i, (prg, chr_rom, chr_ram, prg_ram, mirror) in enumerate(
                [(32 * K, 0, 8 * K, 0, 0), (128 * K, 0, 8 * K, 0, 1), (256 * K, 8 * K, 0, 8 * K, 0), (96 * K, 0, 8 * K, 0, 1), (64 * K, 0, 16 * K, 0, 0), (512 * K, 0, 8 * K, 8 * K, 1)]):
            out.append((f"uxrom{mapper}-{i}", simple_board(mapper, 0, prg, chr_rom, chr_ram, prg_ram, mirror, 50 + i, n).text()))
    return out


@board("cnrom")
def cnrom_cases(n):
    out = []
    for mapper in (3, 185):
        for i, (prg, chr_rom, prg_ram, mirror) in enumerate(
                [(16 * K, 32 * K, 0, 0), (32 * K, 32 * K, 0, 1), (32 * K, 8 * K, 8 * K, 0), (32 * K, 24 * K, 0, 1), (16 * K, 16 * K, 4 * K, 0)]):
            s = Script(cfg(mapper, 0, prg, chr_rom, 0, prg_ram, mirror, 60 + i))
            full_probe(s)
            for v in range(256):
                s.w(0x8000 + random.randrange(0x8000), v)
                full_probe(s)
            s.w(0x8000, 0x11)
            full_probe(s)
            for _ in range(n):
                double_write(s, 0x8000 + random.randrange(0x8000), random.choice([0x11, random.randrange(256)]))
                probe(s, 3)
                s.w(0x6000 + random.randrange(0x2000), random.randrange(256))
                s.r(0x6000 + random.randrange(0x2000))
                s.pw(0x2000 + random.randrange(0x1000), random.randrange(256))
            out.append((f"cnrom{mapper}-{i}", s.text()))
    return out


@board("axrom")
def axrom_cases(n):
    out = []
    for i, (prg, chr_rom, chr_ram) in enumerate([(32 * K, 0, 8 * K), (128 * K, 0, 8 * K), (256 * K, 0, 8 * K), (96 * K, 8 * K, 0), (512 * K, 0, 16 * K)]):
        out.append((f"axrom{i}", simple_board(7, 0, prg, chr_rom, chr_ram, 0, 0, 70 + i, n).text()))
    return out


@board("mmc1")
def mmc1_cases(n):
    out = []
    for i, (prg, chr_rom, chr_ram, prg_ram, mirror) in enumerate(
            [(32 * K, 8 * K, 0, 0, 0), (128 * K, 128 * K, 0, 8 * K, 1), (256 * K, 0, 8 * K, 8 * K, 0), (512 * K, 0, 8 * K, 32 * K, 1),
             (512 * K, 128 * K, 0, 8 * K, 0), (256 * K, 64 * K, 0, 32 * K, 1), (96 * K, 24 * K, 0, 8 * K, 0), (128 * K, 0, 8 * K, 0, 0)]):
        out.append((f"mmc1-{i}", sxrom_script(prg, chr_rom, chr_ram, prg_ram, mirror, 80 + i, n).text()))
    return out


@board("mmc3")
def mmc3_cases(n):
    out = []
    for sub in (0, 1):
        for i, (prg, chr_rom, chr_ram, prg_ram, mirror) in enumerate(
                [(128 * K, 128 * K, 0, 8 * K, 0), (512 * K, 256 * K, 0, 8 * K, 1), (256 * K, 0, 8 * K, 0, 0), (96 * K, 40 * K, 0, 8 * K, 1)]):
            if sub == 1:
                prg_ram = K
            out.append((f"mmc3-{sub}-{i}", mmc3_script(sub, prg, chr_rom, chr_ram, prg_ram, mirror, 90 + i, n).text()))
    orders = [
        ["latch", "reload", "enable"],
        ["enable", "latch", "reload"],
        ["latch", "enable"],
        ["reload", "latch", "enable"],
        ["latch", "reload", "enable", "disable", "enable"],
        ["latch", "reload", "enable", "reload", "disable"],
        ["disable", "latch", "reload", "enable"],
    ]
    reloads = [0, 1, 2, 3, 7, 0x7f, 0x80, 0xfe, 0xff]
    idx = 0
    for pattern in ("bg0sp1", "bg1sp0", "toggle", "bg0", "bg1sp1"):
        for reload in reloads:
            for order in orders:
                idx += 1
                if pattern == "bg1sp1" and idx % 3:
                    continue
                s = mmc3_irq_script(0, 128 * K, 128 * K, idx % 2, idx, reload, order, pattern, 40)
                out.append((f"mmc3irq-{pattern}-{reload}-{'.'.join(o[:2] for o in order)}", s.text()))
                if idx % 4 == 0:
                    s = mmc3_irq_script(1, 128 * K, 128 * K, idx % 2, idx, reload, order, pattern, 40, K)
                    out.append((f"mmc6irq-{pattern}-{reload}-{'.'.join(o[:2] for o in order)}", s.text()))
    return out


def run(binary, script, out):
    with open(out, "w") as f:
        p = subprocess.run([binary], input=script, text=True, stdout=f)
    return p.returncode


def compare(pa, pr):
    events = irqs = bad = 0
    first = None
    with open(pa) as fa, open(pr) as fr:
        for n, (la, lr) in enumerate(zip_longest(fa, fr), 1):
            if la is None or lr is None:
                bad += 1
                if first is None:
                    first = (n, "length differs", "length differs")
                continue
            if la[0] == "E":
                events += 1
            else:
                irqs += 1
            if la != lr:
                bad += 1
                if first is None:
                    first = (n, la.strip(), lr.strip())
    return events, irqs, bad, first


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--ares", required=True)
    ap.add_argument("--relift", required=True)
    ap.add_argument("--boards", default=",".join(BOARDS))
    ap.add_argument("--random-scripts", type=int, default=40)
    ap.add_argument("--seed", type=int, default=7)
    ap.add_argument("--work", default=os.environ.get("TMPDIR", "."))
    a = ap.parse_args()
    random.seed(a.seed)
    total_bad = 0
    for name in a.boards.split(","):
        ev = ir = bad = 0
        for case, script in BOARDS[name](a.random_scripts):
            pa = os.path.join(a.work, "mapper-ares.out")
            pr = os.path.join(a.work, "mapper-relift.out")
            ra = run(a.ares, script, pa)
            rr = run(a.relift, script, pr)
            if ra or rr:
                print(f"{name} {case}: exit ares {ra} relift {rr}")
                bad += 1
                continue
            e, i, b, first = compare(pa, pr)
            ev += e
            ir += i
            bad += b
            if b:
                print(f"{name} {case}: {b} mismatches, first at line {first[0]}:\n  ares   {first[1]}\n  relift {first[2]}")
                with open(os.path.join(a.work, f"mapper-fail-{case}.script"), "w") as f:
                    f.write(script)
        print(f"{name}: events compared {ev}, irq edges {ir}, mismatches {bad}", flush=True)
        total_bad += bad
    if total_bad:
        sys.exit(1)


main()
