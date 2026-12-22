#!/usr/bin/env python3
"""Stage just the local sources/headers used to compile the builtin roster."""
from pathlib import Path
import shutil
import sys

root = Path.cwd()
out = Path(sys.argv[1])
roster = Path(__file__).with_name("builtins.list").read_text().splitlines()
inputs = set()
for src in roster:
    name = "cpu_model.c" if src == "cpu_model/x86.c" else Path(src).name
    deps = Path(name + ".d").read_text().replace("\\\n", " ").split(":", 1)[1]
    for dep in deps.split():
        path = Path(dep).resolve()
        if path.is_relative_to(root):
            inputs.add(path.relative_to(root))
        elif not path.is_relative_to(root.parents[2] / "libunwind/include"):
            raise SystemExit(f"unexpected dependency: {path}")
    if Path(src) not in inputs:
        raise SystemExit(f"missing source: {src}")
for path in sorted(inputs):
    (out / path).parent.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(path, out / path)
print(f"staged {len(inputs)} compiler-rt sources and headers")
