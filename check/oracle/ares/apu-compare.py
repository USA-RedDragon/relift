#!/usr/bin/env python3
"""SPDX-License-Identifier: MIT

Compares relift's 2A03 APU (runtime/guests/nes/apu.c) with ares on scripted register writes.

Usage: apu-compare.py --ares FILE --relift FILE [--cycles N] [--seed N] [--work DIR]

FILE for --ares is apu-step (check/oracle/ares/build-step.sh), for --relift the
nes_apu_script binary (make -C runtime BUILD=... build/.../nes_apu_script). A
fixed script that exercises every channel, both sweep units, the envelope, both
frame counter modes, the DMC with a synthetic sample and its DMA, and status
reads runs on NTSC and PAL, then random scripts over the whole register range
run on both. Every CPU cycle's pulse, triangle, noise and DMC outputs, mixed
sample and IRQ line, every status read and every DMA length must be identical.
Prints the number of cycles compared and the mismatches; exits 1 on any
mismatch or when fewer than --cycles cycles were compared per region.
"""
import argparse
import os
import random
import subprocess
import sys

REG = 0x4000


def w(t, a, v):
    return f"{t} w {a:x} {v:x}"


def fixed_script(cycles):
    ev = []
    t = 100
    ev.append(w(t, 0x4015, 0x1f))
    ev.append(w(t, 0x4000, 0xbf))
    ev.append(w(t, 0x4001, 0x00))
    ev.append(w(t, 0x4002, 0x40))
    ev.append(w(t, 0x4003, 0x08))
    ev.append(w(t, 0x4004, 0x5f))
    ev.append(w(t, 0x4005, 0x91))
    ev.append(w(t, 0x4006, 0x80))
    ev.append(w(t, 0x4007, 0x1a))
    ev.append(w(t, 0x4008, 0xff))
    ev.append(w(t, 0x400a, 0x30))
    ev.append(w(t, 0x400b, 0x08))
    ev.append(w(t, 0x400c, 0x35))
    ev.append(w(t, 0x400e, 0x04))
    ev.append(w(t, 0x400f, 0x08))
    ev.append(w(t, 0x4010, 0x8e))
    ev.append(w(t, 0x4011, 0x20))
    ev.append(w(t, 0x4012, 0x04))
    ev.append(w(t, 0x4013, 0x08))
    ev.append(w(t, 0x4015, 0x1f))
    t = 60000
    rng = random.Random(1)
    while t < cycles:
        t += rng.choice([3000, 7000, 12000, 29000, 40000, 90000])
        ev.append(f"{t} d")
        ev.append(f"{t + 1} r")
        group = rng.randrange(8)
        if group == 0:
            ev.append(w(t + 2, 0x4017, rng.choice([0x00, 0x40, 0x80, 0xc0])))
        elif group == 1:
            ev.append(w(t + 2, 0x4015, rng.randrange(32)))
        elif group == 2:
            ev.append(w(t + 2, 0x4001, rng.randrange(256)))
            ev.append(w(t + 3, 0x4005, rng.randrange(256)))
        elif group == 3:
            ev.append(w(t + 2, 0x4003, rng.randrange(256)))
            ev.append(w(t + 3, 0x4007, rng.randrange(256)))
        elif group == 4:
            ev.append(w(t + 2, 0x400e, rng.randrange(256)))
            ev.append(w(t + 3, 0x400f, rng.randrange(256)))
        elif group == 5:
            ev.append(w(t + 2, 0x4010, rng.randrange(256)))
            ev.append(w(t + 3, 0x4015, 0x1f))
        elif group == 6:
            ev.append(w(t + 2, 0x4008, rng.randrange(256)))
            ev.append(w(t + 3, 0x400b, rng.randrange(256)))
        else:
            ev.append(w(t + 2, 0x4000, rng.randrange(256)))
            ev.append(w(t + 3, 0x4004, rng.randrange(256)))
    ev.append(f"{cycles} end")
    return "\n".join(ev) + "\n"


def random_script(rng, cycles):
    addrs = list(range(0x4000, 0x4014)) + [0x4015, 0x4017]
    ev = []
    t = 0
    ev.append(w(0, 0x4015, 0x1f))
    while t < cycles:
        t += rng.choice([0, 1, 2, 5, 11, 40, 200, 1500, 9000, 30000])
        r = rng.random()
        if r < 0.05:
            ev.append(f"{t} r")
        elif r < 0.12:
            ev.append(f"{t} d")
        elif r < 0.15:
            ev.append(w(t, 0x4015, rng.randrange(32)))
        elif r < 0.20:
            ev.append(w(t, 0x4017, rng.randrange(256)))
        else:
            ev.append(w(t, rng.choice(addrs), rng.randrange(256)))
    ev.append(f"{cycles} end")
    return "\n".join(ev) + "\n"


def run(binary, script, pal, out):
    with open(out, "w") as f:
        subprocess.run([binary] + (["--pal"] if pal else []), input=script, text=True, stdout=f, check=True)


def compare(pa, pr):
    n = 0
    bad = 0
    first = None
    with open(pa) as fa, open(pr) as fr:
        for la, lr in zip(fa, fr):
            n += 1
            if la != lr:
                bad += 1
                if first is None:
                    first = (n, la.strip(), lr.strip())
        if fa.read() or fr.read():
            bad += 1
            if first is None:
                first = (n, "length differs", "length differs")
    return n, bad, first


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--ares", required=True)
    ap.add_argument("--relift", required=True)
    ap.add_argument("--cycles", type=int, default=1200000)
    ap.add_argument("--random-scripts", type=int, default=20)
    ap.add_argument("--random-cycles", type=int, default=300000)
    ap.add_argument("--seed", type=int, default=7)
    ap.add_argument("--work", default=os.environ.get("TMPDIR", "."))
    a = ap.parse_args()
    rng = random.Random(a.seed)
    total = 0
    mismatches = 0
    short = False
    fixed_by_region = {}
    for pal in (False, True):
        label = "pal" if pal else "ntsc"
        cases = [("fixed", fixed_script(a.cycles))]
        cases += [(f"random{i}", random_script(rng, a.random_cycles)) for i in range(a.random_scripts)]
        for name, script in cases:
            pa = os.path.join(a.work, "apu-ares.out")
            pr = os.path.join(a.work, "apu-relift.out")
            run(a.ares, script, pal, pa)
            run(a.relift, script, pal, pr)
            n, bad, first = compare(pa, pr)
            total += n
            mismatches += bad
            if name == "fixed":
                fixed_by_region[label] = n
                if n < a.cycles:
                    short = True
            if bad:
                print(f"{label} {name}: {bad} mismatches, first at line {first[0]}: ares {first[1]} relift {first[2]}")
                with open(os.path.join(a.work, f"apu-fail-{label}-{name}.script"), "w") as f:
                    f.write(script)
    for label, n in fixed_by_region.items():
        print(f"{label} fixed script: {n} lines compared")
    print(f"lines compared: {total}")
    print(f"mismatches: {mismatches}")
    if mismatches or short:
        sys.exit(1)


main()
