#!/usr/bin/env python3
"""Compares relift's T6W28 (runtime/guests/ngp/t6w28.c) with ares on random write scripts.

Usage: t6w28-compare.py --ares FILE --relift FILE [--scripts N] [--events N] [--seed N] [--work DIR]

FILE for --ares is t6w28-step (check/oracle/ares/build-step.sh), for --relift the
ngp_t6w28_script binary (make -C runtime BUILD=... build/.../ngp_t6w28_script). Each
script writes both ports, both DACs and the output select; the per-sample outputs (the
eight attenuations and the two mixed values, as hexadecimal floats) must be identical.
Prints the number of samples compared and the mismatches; exits 1 on any mismatch.
"""
import argparse
import os
import random
import subprocess
import sys


def make_script(rng, events):
    mode = rng.randrange(4)
    t = 0
    lines = ["0 s 85"]
    for _ in range(events):
        t += rng.choice([0, 1, 3, 7, 32, 33, 63, 100, 240, 800, 4000]) if mode != 3 else rng.randrange(0, 80)
        r = rng.random()
        port = rng.choice("lr")
        if r < 0.04:
            lines.append(f"{t} {rng.choice('ab')} {rng.randrange(256)}")
            continue
        if r < 0.07:
            lines.append(f"{t} s {rng.choice([0x55, 0xAA, 0x55, rng.randrange(256)])}")
            continue
        if mode == 0:
            v = rng.randrange(256)
        elif r < 0.30:
            v = 0x80 | rng.randrange(4) << 5 | rng.randrange(16)
        elif r < 0.50:
            v = 0x90 | rng.randrange(4) << 5 | rng.randrange(16)
        elif r < 0.70:
            v = rng.randrange(0x40)
        elif r < 0.85:
            v = 0xE0 | rng.randrange(8)
        else:
            v = 0x80 | rng.randrange(3) << 5 | rng.randrange(4)
        lines.append(f"{t} {port} {v}")
    lines.append(f"{t + rng.randrange(1, 9000)} end")
    return "\n".join(lines) + "\n"


def run(binary, script, out):
    with open(out, "w") as f:
        subprocess.run([binary], input=script, text=True, stdout=f, check=True)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--ares", required=True)
    ap.add_argument("--relift", required=True)
    ap.add_argument("--scripts", type=int, default=100)
    ap.add_argument("--events", type=int, default=1500)
    ap.add_argument("--seed", type=int, default=7)
    ap.add_argument("--work", default=os.environ.get("TMPDIR", "."))
    a = ap.parse_args()
    rng = random.Random(a.seed)
    samples = 0
    mismatches = 0
    first = None
    for i in range(a.scripts):
        script = make_script(rng, a.events)
        pa = os.path.join(a.work, "t6w28-ares.out")
        pr = os.path.join(a.work, "t6w28-relift.out")
        run(a.ares, script, pa)
        run(a.relift, script, pr)
        with open(pa) as fa, open(pr) as fr:
            n = 0
            for la, lr in zip(fa, fr):
                n += 1
                if la != lr:
                    mismatches += 1
                    if first is None:
                        first = (i, n, la.strip(), lr.strip())
            if len(fa.read()) + len(fr.read()):
                mismatches += 1
        samples += n
        if mismatches and first:
            with open(os.path.join(a.work, "t6w28-fail.script"), "w") as f:
                f.write(script)
    print(f"samples compared: {samples}")
    print(f"mismatches: {mismatches}")
    if mismatches:
        print(f"first: script {first[0]} sample {first[1]}: ares {first[2]} relift {first[3]}")
        sys.exit(1)


main()
