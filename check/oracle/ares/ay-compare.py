#!/usr/bin/env python3
"""Compares relift's AY-3-8910 (runtime/guests/sms/ay8910.c, emu2149 core) with ares' AY-3-8910.

Usage: ay-compare.py --ares ay-step --relift sms_ay_script [--scripts N] [--events N] [--seed N] [--mode tone|env|mix|noise]

Modes (each prints samples compared, channel-level differences, register read and port write differences):
  tone   random tone periods set at power-up, then random volume and mixer writes, noise off: exact.
  env    random envelope shape and period set at power-up (each shape 0-15), then volume, mixer and
         envelope-select writes: exact once the envelope period given to ares is doubled (ares steps one
         level every EP samples in one step, emu2149 in two half-steps of EP; the script builder doubles
         register 11 for ares and keeps register 12 at 0).
  mix    tone and envelope channels together, same setup: exact.
  dynamic  like mix but tone/envelope periods and the envelope shape are also rewritten mid-run. Informational:
         it differs by design. After such a write ares keeps its up-counter phase (a shorter period toggles at
         once and restarts at 0, a shape write only reloads the level) while emu2149 subtracts the period from
         its counter (tone) and restarts the envelope on a half-step boundary, so edges move by up to one period.
  noise  the noise bit stream with one tone-off channel: both chips run the same 17-bit sequence (x^17+x^14+1)
         with inverted polarity from different start phases, so the relift stream must appear inside the
         ares stream (found by search) and match exactly over the overlap.
Exits 1 on any difference.
"""
import argparse
import random
import subprocess
import sys


def w(t, reg, v):
    return [f"{t} a {reg}", f"{t} w {v}"]


def make_script(rng, events, mode):
    t = 0
    a, r = [], []
    def both(lines):
        a.extend(lines)
        r.extend(lines)
    both(w(0, 7, 0x3F))
    for c in range(3):
        both(w(0, 2 * c, rng.randrange(1, 256)))
        both(w(0, 2 * c + 1, rng.randrange(4)))
    both(w(0, 12, 0))
    ev = rng.randrange(1, 128)
    a.extend(w(0, 11, 2 * ev))
    r.extend(w(0, 11, ev))
    both(w(0, 13, rng.randrange(16)))
    for _ in range(events):
        t += rng.choice([0, 1, 3, 16, 17, 31, 120, 400, 2000, 6000])
        if mode != "dynamic":
            reg = rng.choice([8, 9, 10, 7])
        else:
            reg = rng.choice([0, 1, 2, 3, 4, 5, 7, 8, 9, 10, 11, 13])
        if reg == 7:
            v = rng.choice([0x38, 0x3F, 0x3E, 0x3D, 0x3B, 0x38 | rng.randrange(8)])
            if mode == "env":
                v = 0x3F
            if mode == "tone":
                v |= 0x38
        elif reg in (8, 9, 10):
            v = rng.randrange(32 if mode != "tone" else 16)
            if mode == "tone":
                v &= 15
        elif reg in (1, 3, 5):
            v = rng.randrange(16)
        elif reg in (0, 2, 4):
            v = rng.randrange(1, 256)
        elif reg == 11:
            v = rng.randrange(1, 128)
            a.extend(w(t, 11, 2 * v))
            r.extend(w(t, 11, v))
            continue
        else:
            v = rng.randrange(16)
        both(w(t, reg, v))
        if rng.random() < 0.1:
            both([f"{t} r"])
    end = f"{t + rng.randrange(1, 5000)} end"
    a.append(end)
    r.append(end)
    return "\n".join(a) + "\n", "\n".join(r) + "\n"


def run(binary, script):
    return subprocess.run([binary], input=script, text=True, capture_output=True, check=True).stdout.splitlines()


def compare_lines(la, lr):
    samples = diff = other = 0
    if len(la) != len(lr):
        other += 1
    for x, y in zip(la, lr):
        if x[0] in "rp":
            if x != y:
                other += 1
            continue
        samples += 1
        if x.split()[:3] != y.split()[:3]:
            diff += 1
    return samples, diff, other


def noise_mode(a):
    rng = random.Random(a.seed)
    samples = diff = other = 0
    for i in range(a.scripts):
        period = 1 + i % 3
        script = "\n".join(w(0, 7, 0x37) + w(0, 8, 15) + w(0, 6, period) + [f"{16 * (2 * period * 131071 + 30000)} end"]) + "\n"
        la = run(a.ares, script)
        lr = run(a.relift, script)
        ba = [1 if x.split()[0] != "0" else 0 for x in la]
        br = [0 if x.split()[0] != "0" else 1 for x in lr[:20000]]
        pat = "".join(map(str, br[:600]))
        pos = "".join(map(str, ba)).find(pat)
        if pos < 0:
            other += 1
            print(f"script {i}: relift noise stream not found in ares stream (period {period})")
            continue
        n = min(len(ba) - pos, len(br))
        samples += n
        diff += sum(1 for k in range(n) if ba[pos + k] != br[k])
        print(f"script {i}: period {period} aligned at ares sample {pos}, {n} samples")
    return samples, diff, other


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--ares", required=True)
    ap.add_argument("--relift", required=True)
    ap.add_argument("--scripts", type=int, default=50)
    ap.add_argument("--events", type=int, default=300)
    ap.add_argument("--seed", type=int, default=7)
    ap.add_argument("--mode", default="mix")
    a = ap.parse_args()
    if a.mode == "noise":
        samples, diff, other = noise_mode(a)
    else:
        rng = random.Random(a.seed)
        samples = diff = other = 0
        for _ in range(a.scripts):
            sa, sr = make_script(rng, a.events, a.mode)
            s, d, o = compare_lines(run(a.ares, sa), run(a.relift, sr))
            samples += s
            diff += d
            other += o
    print(f"mode {a.mode}: samples compared {samples}, level differences {diff}, other differences {other}")
    sys.exit(1 if (diff or other) and a.mode != "dynamic" else 0)


main()
