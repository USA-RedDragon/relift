#!/usr/bin/env python3
"""SPDX-License-Identifier: MIT

Compares relift's NES CPU bus timing (runtime/guests/nes/machine.c: OAM DMA, DMC DMA and how they interleave) with ares.

Usage: dma-compare.py --ares FILE --relift FILE [--random-scripts N] [--ops N] [--seed N] [--work DIR]

FILE for --ares is dma-step (check/oracle/ares/build-step.sh), for --relift the
nes_dma_script binary (make -C runtime BUILD=... build/.../nes_dma_script). Each
script is a list of CPU bus operations (reads and writes at chosen addresses,
including $4014 writes, $4016/$4017 and $2007 reads, DMC setup writes) run back
to back. Both sides print every CPU cycle's bus access (halted cycles, the DMA
unit's get and put cycles, dummy reads, OAM writes to $2004, DMC fetch
addresses) and every operation's length (the stall of each DMA); all of it must
be identical. Fixed scripts cover OAM DMA started on even and odd cycles, DMC
fetches during OAM DMA at every offset, DMC fetches on $4016/$4017 and $2007
reads, and DMC on read and write cycles; random scripts follow. Prints cycles
compared, DMAs seen and mismatches; exits 1 on any mismatch.
"""
import argparse
import os
import random
import subprocess
import sys

RAM = [0x0000, 0x0123, 0x07FF, 0x1000]
SPECIAL = [0x4016, 0x4017, 0x2007, 0x2002, 0x4015, 0x8000, 0x4018, 0x0200]


def r(a):
    return f"r {a:x}"


def w(a, v):
    return f"w {a:x} {v:x}"


def dmc_setup(rate, length, loop=False):
    return [w(0x4010, (rate & 15) | (0x40 if loop else 0)), w(0x4012, 0x00), w(0x4013, length), w(0x4015, 0x10)]


def fixed_scripts():
    out = []
    for parity in (0, 1):
        for page in (0x00, 0x02, 0x07, 0x08, 0x80):
            s = [r(0)] * (4 + parity) + [w(0x4014, page)] + [r(0x10), r(0x11)] * 4
            out.append(("oam", s))
    for rate in (15, 14, 12, 8, 0):
        for parity in (0, 1):
            for off in range(0, 40):
                s = dmc_setup(rate, 2) + [r(0)] * (off + parity)
                s += [w(0x4014, 0)] + [r(0x20)] * 600
                out.append(("dmc-in-oam", s))
    for target in (0x4016, 0x4017, 0x2007, 0x2002, 0x4015, 0x0010):
        for rate in (15, 13, 10):
            s = dmc_setup(rate, 8) + [w(0x4016, 1), w(0x4016, 0)]
            s += [r(target)] * 700
            out.append(("dmc-on-" + hex(target), s))
            s = dmc_setup(rate, 8) + [r(0)] * 3 + [w(0x0000 + i, i) for i in range(400)]
            out.append(("dmc-on-write", s))
    for off in range(0, 60):
        s = dmc_setup(15, 1) + [r(0x30)] * off + [w(0x4014, 3)] + [r(0x4016)] * 600
        out.append(("oam-then-4016", s))
        s = dmc_setup(15, 1) + [r(0x30)] * off + [w(0x4014, 3)] + [r(0x2007)] * 600
        out.append(("oam-then-2007", s))
    s = dmc_setup(15, 255, True) + [r(0)] * 4000
    out.append(("dmc-loop", s))
    return out


def random_script(rng, n):
    s = []
    for _ in range(n):
        k = rng.random()
        if k < 0.04:
            s.append(w(0x4014, rng.choice([0, 1, 2, 7, 8, 0x10, 0x80, 0xC0, 0xFF])))
        elif k < 0.08:
            s.append(w(0x4010, rng.randrange(256)))
        elif k < 0.11:
            s.append(w(0x4012, rng.randrange(256)))
        elif k < 0.14:
            s.append(w(0x4013, rng.choice([0, 1, 2, 5, 255])))
        elif k < 0.2:
            s.append(w(0x4015, rng.choice([0x10, 0x1F, 0x00, rng.randrange(32)])))
        elif k < 0.25:
            s.append(w(0x4016, rng.randrange(2)))
        elif k < 0.45:
            s.append(r(rng.choice(SPECIAL)))
        elif k < 0.55:
            s.append(w(rng.choice(RAM) + rng.randrange(0x100), rng.randrange(256)))
        elif k < 0.6:
            s.append(w(rng.choice([0x2000, 0x2006, 0x2007, 0x4017, 0x4001, 0x8000]), rng.randrange(256)))
        else:
            s.append(r(rng.choice(RAM) + rng.randrange(0x100)))
    return s


def run(binary, script, pal, out):
    with open(out, "w") as f:
        subprocess.run([binary] + (["--pal"] if pal else []), input="\n".join(script) + "\nend\n", text=True, stdout=f, check=True)


def compare(pa, pr):
    n = bad = dmas = 0
    first = None
    with open(pa) as fa, open(pr) as fr:
        for la, lr in zip(fa, fr):
            if la.startswith("O "):
                if int(la[2:]) > 1:
                    dmas += 1
            else:
                n += 1
            if la != lr:
                bad += 1
                if first is None:
                    first = (n, la.strip(), lr.strip())
        if fa.read() or fr.read():
            bad += 1
            if first is None:
                first = (n, "length differs", "length differs")
    return n, dmas, bad, first


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--ares", required=True)
    ap.add_argument("--relift", required=True)
    ap.add_argument("--random-scripts", type=int, default=200)
    ap.add_argument("--ops", type=int, default=3000)
    ap.add_argument("--seed", type=int, default=7)
    ap.add_argument("--work", default=os.environ.get("TMPDIR", "."))
    a = ap.parse_args()
    rng = random.Random(a.seed)
    cycles = dmas = mismatches = scripts = 0
    for pal in (False, True):
        label = "pal" if pal else "ntsc"
        cases = fixed_scripts() + [(f"random{i}", random_script(rng, a.ops)) for i in range(a.random_scripts)]
        for name, script in cases:
            pa = os.path.join(a.work, "dma-ares.out")
            pr = os.path.join(a.work, "dma-relift.out")
            run(a.ares, script, pal, pa)
            run(a.relift, script, pal, pr)
            n, d, bad, first = compare(pa, pr)
            scripts += 1
            cycles += n
            dmas += d
            mismatches += bad
            if bad:
                print(f"{label} {name}: {bad} mismatches, first at cycle line {first[0]}: ares {first[1]} relift {first[2]}")
                with open(os.path.join(a.work, f"dma-fail-{label}-{scripts}.script"), "w") as f:
                    f.write("\n".join(script) + "\n")
    print(f"scripts: {scripts}")
    print(f"cycles compared: {cycles}")
    print(f"DMAs (operations longer than one cycle): {dmas}")
    print(f"mismatches: {mismatches}")
    if mismatches:
        sys.exit(1)


main()
