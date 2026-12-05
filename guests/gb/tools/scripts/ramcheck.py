"""ramcheck.py ROM MODEL INPUT FRAMES [--gbrom BIN] [--ramtrace BIN]: the instructions a run executes from RAM that the build predicts no code for.

MODEL is 0 for a DMG and 1 for a colour cartridge, INPUT 1 to press A and
Start on a schedule and 0 for no input. Each missing instruction is
classed by the release runtime's rule: its eight bytes are a run of the ROM
with at least three distinct values (code copied from the cartridge that
the build missed, which stops the run) or not (code written at run time,
which the interpreter runs). Prints one JSON line. Needs `relift-gbrom`
(`cargo build --release -p relift-gb-tools`) and the `ramtrace` example
(`cargo build --release --manifest-path guests/gb/devices/Cargo.toml
--example ramtrace`); `--gbrom` and `--ramtrace` name them, else they are
found in `target/release` below the directory of this script's workspace.
"""
import json
import os
import subprocess
import sys

args = sys.argv[1:]


def option(name, default):
    if name in args:
        i = args.index(name)
        v = args[i + 1]
        del args[i:i + 2]
        return v
    return default


root = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "..", ".."))
gbrom = option("--gbrom", os.path.join(root, "target", "release", "relift-gbrom"))
ramtrace = option("--ramtrace", os.path.join(root, "guests", "gb", "devices", "target", "release", "examples", "ramtrace"))
rom_path, model, inp, frames = args[:4]
rom = open(rom_path, "rb").read()
fns = json.loads(subprocess.run([gbrom, "functions", "--json", "--summary", rom_path], capture_output=True, text=True, check=True).stdout)
ops = {(o["addr"], o["key"]) for o in fns["ram_ops"]["ops"]}
unbound = fns["ram_ops"].get("unbound", [])
trace = subprocess.run([ramtrace, rom_path, model, frames, inp], capture_output=True, text=True, check=True).stdout.splitlines()
last = None
copied, written = [], 0
for line in trace:
    p = line.split()
    if p[0] == "E":
        last = (p[1], p[2], p[3])
    elif p[0] == "X":
        a, o = int(p[1], 16), int(p[2], 16)
        if (a, o) in ops:
            continue
        run = bytes.fromhex(p[4])
        if any(s <= a < e for s, e in unbound) or len(set(run)) < 3 or rom.find(run) < 0:
            written += 1
        else:
            copied.append((p[1], p[2], p[4], last))
print(json.dumps({"rom": os.path.basename(rom_path), "predicted": len(ops), "copied_missing": len(copied), "written": written, "first": copied[:4]}))
