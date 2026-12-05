#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Compares relift's PS1 SPU output with Mednafen's, sample for sample.

Usage: spu-compare.py --mednafen FILE --relift FILE --exe FILE [--frames N] [--seconds N] [--work DIR]

--mednafen is the binary built by check/oracle/mednafen/build.sh (it writes the
SPU's 44100 Hz output, before Mednafen's 75% headroom scaling, to the file named
by RELIFT_SPU_DUMP). --relift is the PS1 test harness that the relift-ps1 lift
tests leave in target/tmp/ps1run-<name>/ps1run (it writes the same stream to the
file named by RELIFT_PS1_SPU_OUT). --exe is the PS-EXE both run.

Mednafen boots the BIOS named by RELIFT_PS1_ORACLE_BIOS and starts the EXE when
the BIOS would start its shell; relift starts it at once. The two streams are
aligned on their first nonzero frame (both are silent until the program keys
voices on) and the next N frames must be identical. Prints the frames compared
and the first mismatches; exits 1 on any mismatch, 2 when the BIOS is not set
(nothing compared).
"""
import argparse
import array
import os
import subprocess
import sys


def frames(path):
    a = array.array("h")
    with open(path, "rb") as f:
        a.frombytes(f.read())
    if sys.byteorder != "little":
        a.byteswap()
    return a


def first_nonzero(a):
    for i in range(0, len(a) - 1, 2):
        if a[i] or a[i + 1]:
            return i // 2
    return None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--mednafen", required=True)
    ap.add_argument("--relift", required=True)
    ap.add_argument("--exe", required=True)
    ap.add_argument("--frames", type=int, default=44100)
    ap.add_argument("--seconds", type=int, default=30)
    ap.add_argument("--work", default="spu-compare-work")
    args = ap.parse_args()
    bios = os.environ.get("RELIFT_PS1_ORACLE_BIOS", "")
    if not bios or not os.path.exists(bios):
        print("skip: RELIFT_PS1_ORACLE_BIOS does not name a BIOS file; nothing compared")
        return 2
    os.makedirs(os.path.join(args.work, "home"), exist_ok=True)
    med_out = os.path.abspath(os.path.join(args.work, "mednafen.raw"))
    rel_out = os.path.abspath(os.path.join(args.work, "relift.raw"))
    env = dict(os.environ)
    env.update(
        HOME=os.path.abspath(os.path.join(args.work, "home")),
        MEDNAFEN_HOME=os.path.abspath(os.path.join(args.work, "home")),
        SDL_VIDEODRIVER="offscreen",
        SDL_AUDIODRIVER="dummy",
        RELIFT_SPU_DUMP=med_out,
    )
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
    env["RELIFT_PS1_SPU_OUT"] = rel_out
    subprocess.run([args.relift, os.path.abspath(args.exe)], env=env, check=True, stdout=subprocess.DEVNULL)
    m = frames(med_out)
    r = frames(rel_out)
    fm, fr = first_nonzero(m), first_nonzero(r)
    if fm is None or fr is None:
        print(f"no sound: mednafen first nonzero {fm}, relift {fr}")
        return 1
    n = min(args.frames, len(m) // 2 - fm, len(r) // 2 - fr)
    bad = 0
    for k in range(n):
        a = (m[2 * (fm + k)], m[2 * (fm + k) + 1])
        b = (r[2 * (fr + k)], r[2 * (fr + k) + 1])
        if a != b:
            if bad < 10:
                print(f"frame {k}: mednafen {a} relift {b}")
            bad += 1
    print(f"aligned at mednafen frame {fm}, relift frame {fr}; {n} frames compared, {bad} differ")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
