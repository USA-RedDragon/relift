#!/usr/bin/env python3
"""Compares relift's YM2612 (runtime/guests/genesis/ym2612.c) with ares on random write scripts.

Usage: ym2612-compare.py --ares FILE --relift FILE [--scripts N] [--events N] [--seed N] [--work DIR]

FILE for --ares is ym2612-step (check/oracle/ares/build-step.sh), for --relift
the genesis_ym2612_script binary (make -C runtime BUILD=... <BUILD>/genesis_ym2612_script).
A script sets up voices (algorithm, feedback, operator levels, rates,
multiples, detune, SSG-EG, pitch, panning), keys them on and off, drives
the LFO, the channel 3 special mode, the DAC and the timers. The per-sample
stereo outputs must be identical. Prints the samples compared and the
mismatches; exits 1 on any mismatch. --log DIR instead replays a sega-oracle
--ym-log run (DIR/ym.tsv, the port writes and restarts of the console's YM2612
by sample index) into relift and compares every sample with DIR/ym.pcm, the
samples ares made in the full machine.
"""
import argparse
import os
import random
import subprocess
import sys


def make_script(rng, events):
    n = 0
    lines = []

    def w(bank, reg, val):
        lines.append(f"{n} w {2 * bank} {reg}")
        lines.append(f"{n} w {2 * bank + 1} {val & 0xFF}")

    for _ in range(events):
        n += rng.choice([0, 0, 1, 2, 5, 13, 40, 150, 600])
        r = rng.random()
        bank = rng.randrange(2)
        ch = rng.randrange(3)
        op = rng.randrange(4) * 4
        if r < 0.40:
            reg = rng.choice([0x30, 0x40, 0x50, 0x60, 0x70, 0x80, 0x90]) + op + ch
            val = rng.randrange(256)
            if reg & 0xF0 == 0x40:
                val &= rng.choice([0x7F, 0x1F, 0x0F])
            w(bank, reg, val)
        elif r < 0.55:
            w(bank, 0xA4 + ch, rng.randrange(0x40))
            w(bank, 0xA0 + ch, rng.randrange(256))
        elif r < 0.62:
            w(bank, 0xB0 + ch, rng.randrange(64))
        elif r < 0.67:
            w(bank, 0xB4 + ch, rng.choice([0xC0, 0x80, 0x40, 0xC0 | rng.randrange(64)]))
        elif r < 0.80:
            w(0, 0x28, rng.randrange(16) << 4 | rng.choice([0, 1, 2, 4, 5, 6, 3]))
        elif r < 0.84:
            w(0, 0x22, rng.randrange(16))
        elif r < 0.88:
            w(0, 0x27, rng.randrange(256))
        elif r < 0.91:
            w(0, rng.choice([0x24, 0x25, 0x26]), rng.randrange(256))
        elif r < 0.94:
            w(0, 0x2B, rng.choice([0, 0x80]))
        elif r < 0.97:
            w(0, 0x2A, rng.randrange(256))
        else:
            w(0, rng.choice([0xA8, 0xA9, 0xAA, 0xAC, 0xAD, 0xAE]), rng.randrange(256))
    lines.append(f"{n + rng.randrange(1, 3000)} end")
    return "\n".join(lines) + "\n"


def run(binary, script, out):
    with open(out, "w") as f:
        subprocess.run([binary], input=script, text=True, stdout=f, check=True)


def compare(a, script):
    pa = os.path.join(a.work, "ym-ares.out")
    pr = os.path.join(a.work, "ym-relift.out")
    run(a.ares, script, pa)
    run(a.relift, script, pr)
    n = bad = 0
    first = None
    with open(pa) as fa, open(pr) as fr:
        for la, lr in zip(fa, fr):
            n += 1
            if la != lr:
                bad += 1
                if first is None:
                    first = (n - 1, la.strip(), lr.strip())
    return n, bad, first


def compare_log(a):
    import array
    pcm = array.array("h")
    with open(os.path.join(a.log, "ym.pcm"), "rb") as f:
        pcm.frombytes(f.read())
    total = len(pcm) // 2
    lines = []
    with open(os.path.join(a.log, "ym.tsv")) as f:
        for l in f:
            r = l.split()
            if len(r) == 2:
                lines.append(f"{r[0]} r\n")
            elif len(r) == 3:
                lines.append(f"{r[0]} w {r[1]} {r[2]}\n")
    lines.append(f"{total} end\n")
    out = subprocess.run([a.relift], input="".join(lines), text=True, capture_output=True, check=True).stdout.split("\n")
    n = bad = 0
    first = None
    for k in range(total):
        want = f"{pcm[2 * k]} {pcm[2 * k + 1]}"
        got = out[k] if k < len(out) else ""
        n += 1
        if got != want:
            bad += 1
            if first is None:
                first = (k, want, got)
    nonzero = sum(1 for k in range(total) if pcm[2 * k] or pcm[2 * k + 1])
    print(f"writes {sum(1 for l in lines if ' w ' in l)} samples {n} nonzero {nonzero} mismatches {bad}")
    if first:
        print(f"first: sample {first[0]}: ares {first[1]} relift {first[2]}")
    return 1 if bad or not n else 0


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--ares", required=True)
    ap.add_argument("--relift", required=True)
    ap.add_argument("--scripts", type=int, default=50)
    ap.add_argument("--events", type=int, default=1500)
    ap.add_argument("--seed", type=int, default=7)
    ap.add_argument("--log")
    ap.add_argument("--work", default=os.environ.get("TMPDIR", "."))
    a = ap.parse_args()
    rng = random.Random(a.seed)
    scripts = []
    if a.log:
        sys.exit(compare_log(a))
    else:
        scripts = [make_script(rng, a.events) for _ in range(a.scripts)]
    samples = mismatches = 0
    first = None
    for i, s in enumerate(scripts):
        n, bad, f = compare(a, s)
        samples += n
        mismatches += bad
        if f and first is None:
            first = (i,) + f
    print(f"scripts {len(scripts)} samples {samples} mismatches {mismatches}")
    if first:
        print(f"first: script {first[0]} sample {first[1]}: ares {first[2]} relift {first[3]}")
    sys.exit(1 if mismatches or not samples else 0)


if __name__ == "__main__":
    main()
