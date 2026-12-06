#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Compares relift's PS1 MDEC with Mednafen's, word for word.

Usage: mdec-compare.py --mednafen FILE --relift FILE --exe FILE [--seconds N] [--work DIR]

Both write a trace line per MDEC word: "kind word offset", kind 0 a command
word taken, 1 a word the CPU read, 2 a word DMA1 read with the offset (in
words) it is moved by in RAM. The Mednafen build from build.sh writes it to
RELIFT_MDEC_TRACE, the relift harness (target/tmp/ps1run-mdec/ps1run) to
RELIFT_PS1_MDEC_TRACE. Each decode command (bits 31-29 = 1) starts a case;
prints per case the words compared and how many differ in value and in DMA
offset, and the first differences. Word counts and DMA offsets must match.
Word values may differ: relift's IDCT and colour arithmetic reproduce the
ps1-tests console captures exactly (runtime/guests/ps1/tests/test_mdec.c),
where Mednafen misses 10 of mdec/8bit's 64 bytes and 43 of
mdec/step-by-step-log's 512 words, so a value difference is printed as known
and the console captures, not this script, decide those values. Case 8
(qscale 0) also follows psx-spx where Mednafen does not. Exits 1 on any other
difference, 2 when the BIOS is not set.
"""
import argparse
import os
import subprocess
import sys

ARITH = ("relift's IDCT and colour arithmetic follow the ps1-tests console captures, "
         "which Mednafen's do not reproduce")
KNOWN = {
    8: "psx-spx: q_scale 0 stores each value times 2 in run-length order, without zigzag and without the quant table "
       "(DC too); Mednafen applies the zigzag and uses the quant table for the DC term",
}


def trace(path):
    cases = []
    with open(path) as f:
        for line in f:
            k, w, o = line.split()
            k, w, o = int(k), int(w, 16), int(o)
            if k == 0:
                if w >> 29 == 1:
                    cases.append((w, []))
                continue
            if cases:
                cases[-1][1].append((k, w, o))
    return cases


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--mednafen", required=True)
    ap.add_argument("--relift", required=True)
    ap.add_argument("--exe", required=True)
    ap.add_argument("--seconds", type=int, default=20)
    ap.add_argument("--work", default="mdec-compare-work")
    args = ap.parse_args()
    bios = os.environ.get("RELIFT_PS1_ORACLE_BIOS", "")
    if not bios or not os.path.exists(bios):
        print("skip: RELIFT_PS1_ORACLE_BIOS does not name a BIOS file; nothing compared")
        return 2
    home = os.path.abspath(os.path.join(args.work, "home"))
    os.makedirs(home, exist_ok=True)
    med_out = os.path.abspath(os.path.join(args.work, "mednafen.mdec"))
    rel_out = os.path.abspath(os.path.join(args.work, "relift.mdec"))
    for p in (med_out, rel_out):
        if os.path.exists(p):
            os.remove(p)
    env = dict(os.environ)
    env.update(HOME=home, MEDNAFEN_HOME=home, SDL_VIDEODRIVER="offscreen", SDL_AUDIODRIVER="dummy",
               RELIFT_MDEC_TRACE=med_out)
    cmd = [args.mednafen]
    for region in ("na", "eu", "jp"):
        cmd += ["-psx.bios_" + region, bios]
    cmd += ["-psx.bios_sanity", "0", "-psx.region_autodetect", "0", "-psx.region_default", "na",
            "-sound", "0", "-nothrottle", "1", "-video.driver", "softfb", "-video.fs", "0", "-cheats", "0",
            os.path.abspath(args.exe)]
    with open(os.path.join(args.work, "mednafen.log"), "w") as log:
        try:
            subprocess.run(cmd, env=env, stdout=log, stderr=subprocess.STDOUT, timeout=args.seconds)
        except subprocess.TimeoutExpired:
            pass
    env = dict(os.environ)
    env["RELIFT_PS1_MDEC_TRACE"] = rel_out
    subprocess.run([args.relift, os.path.abspath(args.exe)], env=env, check=True, stdout=subprocess.DEVNULL)
    m, r = trace(med_out), trace(rel_out)
    if not m or not r:
        print(f"no trace: mednafen {len(m)} cases, relift {len(r)}")
        return 1
    bad = 0
    for n in range(max(len(m), len(r))):
        cm, a = m[n] if n < len(m) else (None, [])
        cr, b = r[n] if n < len(r) else (None, [])
        dv = sum(1 for k in range(max(len(a), len(b))) if k >= len(a) or k >= len(b) or a[k][:2] != b[k][:2])
        do = sum(1 for k in range(min(len(a), len(b))) if a[k][2] != b[k][2])
        c = cm if cm is not None else cr
        print(f"case {n + 1} (command {c:08x}): mednafen {len(a)} words, relift {len(b)}; {dv} differ in value, {do} in DMA offset")
        shown = 0
        for k in range(max(len(a), len(b))):
            x = a[k] if k < len(a) else None
            y = b[k] if k < len(b) else None
            if x != y and shown < 3:
                print(f"  word {k}: mednafen {x}, relift {y}")
                shown += 1
        if len(a) != len(b):
            bad += 1
        if dv and len(a) == len(b):
            print(f"  known: {KNOWN.get(n + 1, ARITH)}")
            dv = 0
        bad += dv + do
    print(f"{bad} unexplained differences")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
