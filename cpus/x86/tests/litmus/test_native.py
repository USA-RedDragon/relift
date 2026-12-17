#!/usr/bin/env python3
"""CPU smoke: all native TSO cases complete with only permitted outcomes."""
import collections
import os
from pathlib import Path
import shlex
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
ITER = 100000
FORBIDDEN = {
    "SB": set(),
    "SB+mfences": {"r0=0 r1=0"},
    "MP": {"r0(y)=1 r1(x)=0"},
    "LB": {"r0=1 r1=1"},
    "IRIW": {"x,y=1,0 y,x=1,0"},
    "2+2W": {"x=1 y=1"},
}

source = HERE / "litmus.c"
assert source.is_file(), "missing native x86 TSO fixture"
with tempfile.TemporaryDirectory(dir=os.environ["TMPDIR"]) as tmp:
    exe = Path(tmp) / "litmus"
    subprocess.run([*shlex.split(os.environ.get("CC", "cc")), "-O2", "-fno-builtin",
                    "-pthread", str(source), "-o", str(exe)], check=True, timeout=30)
    output = subprocess.check_output([exe], text=True, timeout=60)

totals = collections.Counter()
for line in output.splitlines():
    name, rest = line.split(" ", 1)
    outcome, count = rest.rsplit(" ", 1)
    assert name in FORBIDDEN, line
    assert outcome not in FORBIDDEN[name], f"forbidden TSO outcome: {line}"
    assert int(count) > 0, line
    totals[name] += int(count)
assert totals == {name: ITER for name in FORBIDDEN}, totals
print("native x86 TSO: six complete outcome sets, no forbidden outcomes")
