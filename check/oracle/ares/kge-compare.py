#!/usr/bin/env python3
"""Compares relift's K1GE/K2GE (runtime/guests/ngp/kge.c) with ares on random VRAM and register states.

Usage: kge-compare.py --ares FILE --relift FILE [--scripts N] [--frames N] [--seed N] [--work DIR]

FILE for --ares is kge-step (check/oracle/ares/build-step.sh), for --relift the
ngp_kge_script binary (make -C runtime BUILD=... build/.../ngp_kge_script). Each
script fills the tile maps, characters, sprites, palettes and scroll, window and priority
registers with random values (some scripts change registers on later lines), runs
whole frames and reads registers back. Every output line (the register reads, the interrupt
line changes with their clocks, and every framebuffer pixel) must be identical. Both the
K2GE and the K1GE run each script. Prints the pixels and lines compared and the mismatches
(a pixel mismatch counts once per pixel); exits 1 on any mismatch.
"""
import argparse
import os
import random
import subprocess
import sys

LINE = 515
READS = [0x8000, 0x8002, 0x8003, 0x8004, 0x8005, 0x8006, 0x8008, 0x8009, 0x8010, 0x8012, 0x8020, 0x8021,
         0x8030, 0x8032, 0x8033, 0x8034, 0x8035, 0x8118, 0x8400, 0x8402, 0x87E2, 0x87FE, 0x8100, 0x8101,
         0x8109, 0x8112, 0x8117, 0x8800, 0x8801, 0x8C00, 0x9000, 0x9001, 0xA000, 0xA001, 0x8200, 0x8201]


def fill(rng, lines, t, k2, density):
    def w(addr, val, priv=1):
        lines.append(f"{t} w {addr:04x} {val:02x} {priv}")

    for addr in range(0x9000, 0xA000):
        if rng.random() < density:
            w(addr, rng.randrange(256))
    for addr in range(0xA000, 0xA000 + 16 * rng.choice([8, 32, 128, 512])):
        w(addr, rng.randrange(256) if rng.random() < 0.8 else 0)
    for i in range(64):
        for b in range(4):
            if b == 1:
                w(0x8800 + 4 * i + b, rng.randrange(256))
            else:
                w(0x8800 + 4 * i + b, rng.randrange(256))
    if k2:
        for i in range(64):
            w(0x8C00 + i, rng.randrange(256))
        for addr in range(0x8200, 0x8400):
            w(addr, rng.randrange(256))
    for addr in range(0x8100, 0x8118):
        w(addr, rng.randrange(256))
    for addr in (0x8002, 0x8003, 0x8004, 0x8005, 0x8020, 0x8021, 0x8032, 0x8033, 0x8034, 0x8035):
        w(addr, rng.randrange(256))
    if rng.random() < 0.75:
        w(0x8002, rng.choice([0, 0, 0, rng.randrange(20)]))
        w(0x8003, rng.choice([0, 0, 0, rng.randrange(20)]))
        w(0x8004, rng.choice([160, 255, 200]))
        w(0x8005, rng.choice([152, 255, 200]))
    else:
        w(0x8004, rng.choice([160, 100, 255, rng.randrange(256)]))
        w(0x8005, rng.choice([152, 90, 255, rng.randrange(256)]))
    w(0x8012, rng.randrange(256))
    w(0x8030, rng.randrange(256))
    w(0x8118, rng.randrange(256))
    w(0x8000, rng.randrange(256))
    w(0x8006, rng.choice([0xC6, 0xC6, 152, 160, 0xFF, rng.randrange(256)]))
    w(0x87E2, rng.randrange(256), rng.choice([0, 1, 1]))
    w(0x8400, rng.randrange(256))
    w(0x8402, rng.randrange(256))


def make_script(rng, frames, k2):
    lines = []
    fill(rng, lines, 0, k2, rng.choice([0.2, 0.6, 1.0]))
    t = 0
    for f in range(frames):
        for _ in range(rng.randrange(0, 40)):
            t = rng.randrange(t, t + 20000)
            r = rng.random()
            if r < 0.5:
                lines.append(f"{t} r {rng.choice(READS):04x}")
            else:
                addr = rng.choice([0x8020, 0x8021, 0x8032, 0x8033, 0x8034, 0x8035, 0x8030, 0x8012, 0x8002, 0x8003,
                                   0x8004, 0x8005, 0x8118, 0x8000, 0x8101, 0x8109, 0x8800 + rng.randrange(256),
                                   0x9000 + rng.randrange(0x1000), 0xA000 + rng.randrange(0x2000), 0x87E2,
                                   0x87E0, 0x8006])
                val = rng.randrange(256)
                if addr == 0x87E0 and rng.random() < 0.8:
                    val = 0x52 if rng.random() < 0.3 else 0
                if addr == 0x8006 and rng.random() < 0.7:
                    continue
                lines.append(f"{t} w {addr:04x} {val:02x} {rng.choice([0, 1])}")
        t += LINE * 199
    lines.append(f"{t + rng.randrange(0, 90000)} end")
    return "\n".join(lines) + "\n"


def run(binary, script, k2, out):
    with open(out, "w") as f:
        subprocess.run([binary] + ([] if k2 else ["--k1"]), input=script, text=True, stdout=f, check=True)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--ares", required=True)
    ap.add_argument("--relift", required=True)
    ap.add_argument("--scripts", type=int, default=40)
    ap.add_argument("--frames", type=int, default=3)
    ap.add_argument("--seed", type=int, default=7)
    ap.add_argument("--work", default=os.environ.get("TMPDIR", "."))
    a = ap.parse_args()
    rng = random.Random(a.seed)
    items = 0
    mismatches = 0
    first = None
    for i in range(a.scripts):
        for k2 in (True, False):
            script = make_script(rng, a.frames, k2)
            pa = os.path.join(a.work, "kge-ares.out")
            pr = os.path.join(a.work, "kge-relift.out")
            run(a.ares, script, k2, pa)
            run(a.relift, script, k2, pr)
            with open(pa) as fa, open(pr) as fr:
                la = fa.read().split("\n")
                lr = fr.read().split("\n")
            for n in range(max(len(la), len(lr))):
                x = la[n] if n < len(la) else None
                y = lr[n] if n < len(lr) else None
                if x is None or y is None:
                    mismatches += 1
                    items += 1
                    continue
                if len(x) > 100 and x == y:
                    items += len(x) // 3
                    continue
                if len(x) > 100 and len(x) == len(y):
                    bad = sum(1 for p in range(0, len(x), 3) if x[p:p + 3] != y[p:p + 3])
                    items += len(x) // 3
                    mismatches += bad
                    if first is None:
                        first = (i, k2, n, x[:60], y[:60])
                    continue
                items += 1
                if x != y:
                    mismatches += 1
                    if first is None:
                        first = (i, k2, n, x, y)
            if mismatches:
                with open(os.path.join(a.work, "kge-fail.script"), "w") as f:
                    f.write(script)
                    break
    print(f"items compared: {items}")
    print(f"mismatches: {mismatches}")
    if mismatches:
        print(f"first: script {first[0]} k2={first[1]} line {first[2]}: ares {first[3]} relift {first[4]}")
        sys.exit(1)


main()
