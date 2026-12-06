#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Compares relift's PS1 SIO0 (pad and memory card) with Mednafen's, byte for byte.

Usage: sio-compare.py --mednafen FILE --relift FILE --exe FILE [--seconds N] [--work DIR]

Both write a trace line per SIO0 byte: the byte sent, the byte received and
the cycles from the byte's start to the device's /ACK (0 for none); the
Mednafen build from build.sh writes it to RELIFT_SIO_TRACE, the relift
harness (target/tmp/ps1run-sio/ps1run) to RELIFT_PS1_SIO_TRACE. The traces
start at the program's mark (A5h then 5Ah sent with /CS high) and are split
into cases at each byte 01h or 81h that follows a byte without an /ACK.
Prints per case the bytes compared and how many differ in the byte
received and in the /ACK time, and the first differences. Differences in
KNOWN are where relift follows psx-spx's stated behavior and Mednafen does
not; they are printed as known and do not fail. Exits 1 on any other
difference, 2 when the BIOS is not set.
"""
import argparse
import os
import subprocess
import sys


KNOWN = {
    (4, 6): "psx-spx: Sony card /ACK after the 7th byte of a read is circa 31000 cycles late; Mednafen has no late /ACK",
    (6, 6): "psx-spx: Sony card /ACK after the 7th byte of a read is circa 31000 cycles late; Mednafen has no late /ACK",
}
KNOWN_CASES = {
    7: "psx-spx: Sony cards answer Get ID ('S') with 5A 5D 5C 5D 04 00 00 80; Mednafen ends the exchange",
    11: "psx-spx: acknowledging (CR bit 4) while /ACK is still low re-triggers IRQ7; Mednafen never re-triggers. "
        "This poll acknowledges at once, which hardware-proven drivers do not (PSn00bSDK waits for /ACK high first)",
}


def trace(path):
    rows = []
    with open(path) as f:
        for line in f:
            o, i, a = line.split()
            rows.append((int(o, 16), int(i, 16), int(a)))
    for k in range(len(rows) - 1, 0, -1):
        if rows[k - 1][0] == 0xA5 and rows[k][0] == 0x5A:
            return rows[k + 1:]
    return []


def cases(rows):
    out = []
    for k, r in enumerate(rows):
        if not out or (r[0] in (0x01, 0x81) and rows[k - 1][2] == 0):
            out.append([])
        out[-1].append(r)
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--mednafen", required=True)
    ap.add_argument("--relift", required=True)
    ap.add_argument("--exe", required=True)
    ap.add_argument("--seconds", type=int, default=20)
    ap.add_argument("--work", default="sio-compare-work")
    args = ap.parse_args()
    bios = os.environ.get("RELIFT_PS1_ORACLE_BIOS", "")
    if not bios or not os.path.exists(bios):
        print("skip: RELIFT_PS1_ORACLE_BIOS does not name a BIOS file; nothing compared")
        return 2
    home = os.path.abspath(os.path.join(args.work, "home"))
    os.makedirs(home, exist_ok=True)
    med_out = os.path.abspath(os.path.join(args.work, "mednafen.sio"))
    rel_out = os.path.abspath(os.path.join(args.work, "relift.sio"))
    for p in (med_out, rel_out):
        if os.path.exists(p):
            os.remove(p)
    env = dict(os.environ)
    env.update(HOME=home, MEDNAFEN_HOME=home, SDL_VIDEODRIVER="offscreen", SDL_AUDIODRIVER="dummy",
               RELIFT_SIO_TRACE=med_out)
    cmd = [args.mednafen]
    for region in ("na", "eu", "jp"):
        cmd += ["-psx.bios_" + region, bios]
    cmd += ["-psx.bios_sanity", "0", "-psx.region_autodetect", "0", "-psx.region_default", "na",
            "-psx.input.port1", "gamepad", "-psx.input.port2", "none",
            "-psx.input.port1.memcard", "1", "-psx.input.port2.memcard", "0",
            "-sound", "0", "-nothrottle", "1", "-video.driver", "softfb", "-video.fs", "0", "-cheats", "0",
            os.path.abspath(args.exe)]
    with open(os.path.join(args.work, "mednafen.log"), "w") as log:
        try:
            subprocess.run(cmd, env=env, stdout=log, stderr=subprocess.STDOUT, timeout=args.seconds)
        except subprocess.TimeoutExpired:
            pass
    env = dict(os.environ)
    env["RELIFT_PS1_SIO_TRACE"] = rel_out
    subprocess.run([args.relift, os.path.abspath(args.exe)], env=env, check=True, stdout=subprocess.DEVNULL)
    m, r = cases(trace(med_out)), cases(trace(rel_out))
    if not m or not r:
        print(f"no trace: mednafen {len(m)} cases, relift {len(r)}")
        return 1
    bad = 0
    for n in range(max(len(m), len(r))):
        a = m[n] if n < len(m) else []
        b = r[n] if n < len(r) else []
        din = sum(1 for k in range(max(len(a), len(b))) if k >= len(a) or k >= len(b) or a[k][:2] != b[k][:2])
        dack = sum(1 for k in range(min(len(a), len(b))) if a[k][2] != b[k][2])
        print(f"case {n + 1}: mednafen {len(a)} bytes, relift {len(b)} bytes; {din} differ in data, {dack} in /ACK")
        shown = 0
        for k in range(max(len(a), len(b))):
            x = a[k] if k < len(a) else None
            y = b[k] if k < len(b) else None
            if x != y and shown < 4:
                fx = f"{x[0]:02x}->{x[1]:02x} ack {x[2]}" if x else "-"
                fy = f"{y[0]:02x}->{y[1]:02x} ack {y[2]}" if y else "-"
                print(f"  byte {k}: mednafen {fx}, relift {fy}")
                shown += 1
        if n + 1 in KNOWN_CASES:
            if din + dack:
                print(f"  known: {KNOWN_CASES[n + 1]}")
            continue
        known = [k for k in range(min(len(a), len(b))) if a[k] != b[k] and (n + 1, k) in KNOWN]
        for k in known:
            print(f"  known (byte {k}): {KNOWN[(n + 1, k)]}")
        bad += din + dack - len([k for k in known if a[k][:2] == b[k][:2]])
    print(f"{bad} unexplained differences")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
