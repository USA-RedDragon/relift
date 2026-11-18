#!/usr/bin/env python3
"""Runs the device comparison (gb_devcmp) on the ROMs of ci_cases.toml, each
on the hardware its case names, for at most --frames frames.

  python3 -I devcmp_corpus.py --devcmp BIN --roms DIR --work DIR [--fetch] [--frames N] [--jobs N]

--roms holds the c-sp game-boy-test-roms v7.0 release (--fetch downloads it,
as ci_corpus.py does); local cases use the ROMs gen_roms.py writes into
--work. Exit status 0 when every ROM matches. Standard library only.
"""

import argparse
import concurrent.futures as cf
import importlib.util
import os
import subprocess
import sys
import tomllib

HERE = os.path.dirname(os.path.abspath(__file__))


def corpus_module():
    spec = importlib.util.spec_from_file_location("ci_corpus", os.path.join(HERE, "ci_corpus.py"))
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--devcmp", required=True)
    ap.add_argument("--roms", required=True)
    ap.add_argument("--work", required=True)
    ap.add_argument("--fetch", action="store_true")
    ap.add_argument("--frames", type=int, default=300)
    ap.add_argument("--jobs", type=int, default=os.cpu_count() or 2)
    args = ap.parse_args()
    roms = os.path.abspath(args.roms)
    if args.fetch:
        corpus_module().fetch(roms)
    local = os.path.join(os.path.abspath(args.work), "local-roms")
    subprocess.run([sys.executable, "-I", os.path.join(HERE, "gen_roms.py"), local], check=True)
    with open(os.path.join(HERE, "ci_cases.toml"), "rb") as f:
        cases = tomllib.load(f)["case"]
    runs = {}
    for c in cases:
        path = os.path.join(local if c.get("local") else roms, c["rom"])
        hw = c.get("hardware", c["mode"])
        frames = min(args.frames, int(c.get("timeout_frames", args.frames)))
        runs[(path, hw)] = max(frames, runs.get((path, hw), 0))

    def one(item):
        (path, hw), frames = item
        p = subprocess.run([args.devcmp, "--model", hw, "--frames", str(frames), path], capture_output=True, text=True)
        return p.returncode, f"[{hw}] {p.stdout.strip()}{p.stderr.strip()}"

    failed = 0
    with cf.ThreadPoolExecutor(args.jobs) as ex:
        for rc, line in ex.map(one, sorted(runs.items())):
            print(line)
            failed += rc != 0
    print(f"{len(runs) - failed} of {len(runs)} ROMs match")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
