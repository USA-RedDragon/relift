#!/usr/bin/env python3

import argparse
import os
import random
import subprocess
import sys

GAPS = [0, 0, 1, 2, 30, 143, 144, 145, 300, 1000, 5000, 20000]


class Script:
    def __init__(self, rng):
        self.rng = rng
        self.t = 0
        self.lines = []

    def gap(self):
        self.t += self.rng.choice(GAPS)

    def port(self, p, v):
        self.gap()
        self.lines.append(f"{self.t} w {p} {v}")

    def reg(self, r, v):
        if r < 0x100:
            self.port(0, r)
            self.port(1, v)
        else:
            self.port(2, r & 0xFF)
            self.port(3, v)

    def read(self, p):
        self.gap()
        self.lines.append(f"{self.t} r {p}")

    def finish(self):
        self.t += self.rng.randrange(1, 60000)
        self.lines.append(f"{self.t} end")
        return "\n".join(self.lines) + "\n"


def fm_setup(s, rng):
    r = rng
    s.reg(0x22, r.choice([0, 8, 9, 10, 11, 12, 13, 14, 15]))
    for bank in (0, 0x100):
        for ch in (1, 2):
            s.reg(bank + 0xB0 + ch, r.randrange(256))
            s.reg(bank + 0xB4 + ch, r.randrange(256))
            for slot in range(4):
                o = ch + 4 * slot
                for base in (0x30, 0x40, 0x50, 0x60, 0x70, 0x80, 0x90):
                    v = r.randrange(256)
                    if base == 0x40:
                        v = r.choice([r.randrange(128), r.randrange(32)])
                    if base == 0x50:
                        v = (v & 0xC0) | r.choice([31, 31, 24, r.randrange(32)])
                    if base == 0x90:
                        v = r.choice([0, 0, 0, 8 + r.randrange(8), r.randrange(16)])
                    s.reg(bank + base + o, v)
            s.reg(bank + 0xA4 + ch, r.randrange(0x40))
            s.reg(bank + 0xA0 + ch, r.randrange(256))


def fm_events(s, rng, n):
    r = rng
    for _ in range(n):
        x = r.random()
        if x < 0.30:
            ch = r.choice([1, 2, 5, 6])
            s.reg(0x28, (r.choice([0, 0xF, 0xF, r.randrange(16)]) << 4) | ch)
        elif x < 0.50:
            bank = r.choice([0, 0x100])
            ch = r.choice([1, 2])
            s.reg(bank + 0xA4 + ch, r.randrange(0x40))
            s.reg(bank + 0xA0 + ch, r.randrange(256))
        elif x < 0.58:
            s.reg(0xAC + r.randrange(3), r.randrange(0x40))
            s.reg(0xA8 + r.randrange(3), r.randrange(256))
        elif x < 0.64:
            s.reg(0x27, r.choice([0x00, 0x40, 0x80, 0xC0, 0x41, 0x4F, 0xC0 | 0x1F]))
        elif x < 0.68:
            s.reg(0x22, r.randrange(16))
        elif x < 0.95:
            bank = r.choice([0, 0x100])
            base = r.choice([0x30, 0x40, 0x50, 0x60, 0x70, 0x80, 0x90, 0xB0, 0xB4])
            if base >= 0xB0:
                reg = bank + base + r.choice([1, 2])
            else:
                reg = bank + base + r.choice([1, 2]) + 4 * r.randrange(4)
            s.reg(reg, r.randrange(256))
        else:
            s.reg(r.randrange(0x1D, 0x200), r.randrange(256))


def make_fm(rng, events):
    s = Script(rng)
    fm_setup(s, rng)
    s.reg(0x28, 0xF1)
    s.reg(0x28, 0xF2)
    s.reg(0x28, 0xF5)
    s.reg(0x28, 0xF6)
    fm_events(s, rng, events)
    return s.finish()


def make_ssg(rng, events):
    s = Script(rng)
    for i in range(events):
        x = rng.random()
        if x < 0.35:
            reg = rng.choice([0, 1, 2, 3, 4, 5])
            v = rng.randrange(256) if reg % 2 == 0 else rng.randrange(16)
            if rng.random() < 0.7:
                v = rng.randrange(1, 24) if reg % 2 == 0 else 0
        elif x < 0.45:
            reg, v = 6, rng.randrange(32)
        elif x < 0.6:
            reg, v = 7, rng.choice([0x38, 0x3F, 0x07, 0x00, rng.randrange(64)])
        elif x < 0.8:
            reg, v = 8 + rng.randrange(3), rng.choice([0x0F, 0x10, 0x08, rng.randrange(32)])
        elif x < 0.9:
            reg, v = rng.choice([0x0B, 0x0C]), rng.choice([0, 1, 2, 5, rng.randrange(256)])
        elif x < 0.97:
            reg, v = 0x0D, rng.randrange(16)
        else:
            reg, v = rng.choice([0x0E, 0x0F, rng.randrange(16)]), rng.randrange(256)
        s.reg(reg, v)
        if rng.random() < 0.1:
            s.port(0, rng.randrange(16))
            s.read(1)
    return s.finish()


def make_adpcma(rng, events):
    s = Script(rng)
    s.reg(0x101, rng.choice([0x3F, 0x20, rng.randrange(64)]))
    for _ in range(events):
        x = rng.random()
        ch = rng.randrange(6)
        if x < 0.25:
            start = rng.randrange(0, 0x30)
            s.reg(0x110 + ch, start & 0xFF)
            s.reg(0x118 + ch, start >> 8)
            end = start + rng.choice([0, 1, 2, 5, 20])
            s.reg(0x120 + ch, end & 0xFF)
            s.reg(0x128 + ch, end >> 8)
        elif x < 0.45:
            s.reg(0x108 + ch, rng.choice([0xDF, 0xC0 | rng.randrange(32), rng.randrange(256)]))
        elif x < 0.75:
            s.reg(0x100, rng.choice([1 << ch, rng.randrange(64), 0x80 | rng.randrange(64)]))
        elif x < 0.85:
            s.reg(0x101, rng.randrange(64))
        elif x < 0.9:
            s.reg(0x102, rng.randrange(256))
        elif x < 0.95:
            s.port(0, 0x1C)
            s.port(1, rng.choice([0, 0xFF, rng.randrange(256)]))
        else:
            s.read(2)
            s.read(0)
    return s.finish()


def make_adpcmb(rng, events):
    s = Script(rng)
    for _ in range(events):
        x = rng.random()
        if x < 0.2:
            start = rng.randrange(0, 0x20)
            s.reg(0x12, start & 0xFF)
            s.reg(0x13, start >> 8)
            end = start + rng.choice([0, 1, 3, 10])
            s.reg(0x14, end & 0xFF)
            s.reg(0x15, end >> 8)
        elif x < 0.35:
            d = rng.choice([0x0100, 0x4000, 0x8000, 0xFFFF, rng.randrange(65536)])
            s.reg(0x19, d & 0xFF)
            s.reg(0x1A, d >> 8)
        elif x < 0.45:
            s.reg(0x1B, rng.choice([0xFF, rng.randrange(256)]))
        elif x < 0.55:
            s.reg(0x11, rng.choice([0xC0, 0x80, 0x40, rng.randrange(256)]))
        elif x < 0.65:
            s.reg(0x1B, rng.randrange(256))
        elif x < 0.8:
            s.reg(0x10, rng.choice([0x80, 0x90, 0x81, 0x80 | rng.randrange(256), rng.randrange(256)]))
        elif x < 0.85:
            s.reg(0x18, rng.randrange(256))
        elif x < 0.9:
            s.port(0, 0x1C)
            s.port(1, rng.choice([0, 0xFF, 0x80, rng.randrange(256)]))
        else:
            s.read(2)
            s.read(0)
    return s.finish()


def make_timers(rng, events):
    s = Script(rng)
    for _ in range(events):
        x = rng.random()
        if x < 0.2:
            s.reg(0x24, rng.choice([0, 0xFF, 0xFC, rng.randrange(256)]))
            s.reg(0x25, rng.randrange(4))
        elif x < 0.35:
            s.reg(0x26, rng.choice([0, 0xFF, 0xFE, rng.randrange(256)]))
        elif x < 0.65:
            s.reg(0x27, rng.choice([0x0F, 0x3F, 0x15, 0x2A, 0x00, 0x10, 0x20, 0x4F, 0x80 | rng.randrange(64), rng.randrange(256)]))
        elif x < 0.75:
            s.reg(0x28, rng.choice([0xF2, 0x02, 0xF1, 0xF5]))
        elif x < 0.8:
            s.reg(0xA2, rng.randrange(256))
        else:
            s.read(0)
            s.read(0)
    return s.finish()


def make_mixed(rng, events):
    s = Script(rng)
    fm_setup(s, rng)
    s.reg(0x28, 0xF1)
    s.reg(0x28, 0xF5)
    for i in range(events):
        x = rng.random()
        if x < 0.35:
            fm_events(s, rng, 1)
        elif x < 0.5:
            s.reg(rng.randrange(14), rng.randrange(256))
        elif x < 0.6:
            s.reg(0x08 + rng.randrange(3), 0x0F)
        elif x < 0.7:
            ch = rng.randrange(6)
            s.reg(0x110 + ch, rng.randrange(8))
            s.reg(0x118 + ch, 0)
            s.reg(0x120 + ch, 8 + rng.randrange(8))
            s.reg(0x128 + ch, 0)
            s.reg(0x108 + ch, 0xDF)
            s.reg(0x100, 1 << ch)
        elif x < 0.75:
            s.reg(0x10, rng.choice([0x80, 0x90]))
        elif x < 0.8:
            s.reg(0x19, rng.randrange(256))
            s.reg(0x1A, rng.randrange(256))
            s.reg(0x1B, 0xFF)
            s.reg(0x11, 0xC0)
        elif x < 0.9:
            s.reg(rng.choice([0x24, 0x25, 0x26, 0x27]), rng.randrange(256))
        else:
            s.read(rng.randrange(4))
    return s.finish()


UNITS = {
    "fm": make_fm,
    "ssg": make_ssg,
    "adpcm-a": make_adpcma,
    "adpcm-b": make_adpcmb,
    "timers": make_timers,
    "mixed": make_mixed,
}


def run(binary, script, out):
    with open(out, "w") as f:
        subprocess.run([binary], input=script, text=True, stdout=f, check=True)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--ymfm", required=True)
    ap.add_argument("--relift", required=True)
    ap.add_argument("--units", default=",".join(UNITS))
    ap.add_argument("--scripts", type=int, default=30)
    ap.add_argument("--events", type=int, default=200)
    ap.add_argument("--seed", type=int, default=11)
    ap.add_argument("--work", default=os.environ.get("TMPDIR", "."))
    a = ap.parse_args()
    bad = 0
    for unit in a.units.split(","):
        rng = random.Random(a.seed)
        lines = 0
        mism = 0
        first = None
        for i in range(a.scripts):
            script = UNITS[unit](rng, a.events)
            pa = os.path.join(a.work, "ym2610-ymfm.out")
            pr = os.path.join(a.work, "ym2610-relift.out")
            run(a.ymfm, script, pa)
            run(a.relift, script, pr)
            with open(pa) as fa, open(pr) as fr:
                la = fa.read().split("\n")
                lr = fr.read().split("\n")
            if len(la) != len(lr):
                mism += abs(len(la) - len(lr))
                if first is None:
                    first = (i, "length", len(la), len(lr))
            for n, (x, y) in enumerate(zip(la, lr)):
                lines += 1
                if x != y:
                    mism += 1
                    if first is None:
                        first = (i, n + 1, x, y)
        print(f"{unit}: scripts={a.scripts} lines={lines} mismatches={mism} first={first}")
        bad += mism
    return 1 if bad else 0


sys.exit(main())
