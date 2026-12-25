#!/usr/bin/env python3
"""Fail when a tracked file outside vendor/ holds an unresolved merge conflict.

A line that starts with seven of '<', '>' or '|' followed by a space or the
end of the line, or that is exactly seven '=', is a conflict marker. Files
git sees as binary are skipped. Each marker is printed as path:line.
"""
from pathlib import Path
import re
import subprocess
import sys

MARKER = re.compile(rb"^(?:(?:<{7}|>{7}|\|{7})(?: |$)|={7}$)")
EXEMPT = ("vendor/",)


def tracked_text_files(root):
    out = subprocess.run(
        ["git", "-C", str(root), "grep", "-I", "-l", "-z", "-e", "", "--", "."],
        capture_output=True, check=False,
    ).stdout
    return [p.decode() for p in out.split(b"\0") if p]


def main():
    root = Path(sys.argv[1] if len(sys.argv) > 1 else ".").resolve()
    found = 0
    for name in tracked_text_files(root):
        if name.startswith(EXEMPT):
            continue
        try:
            data = (root / name).read_bytes()
        except OSError:
            continue
        for number, line in enumerate(data.split(b"\n"), 1):
            if MARKER.match(line.rstrip(b"\r")):
                print(f"{name}:{number}: {line.decode(errors='replace').rstrip()}")
                found += 1
    if found:
        print(f"{found} conflict marker line(s); resolve the merge", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
