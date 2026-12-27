#!/usr/bin/env python3
"""Redraws the coverage bars and the README guest table from the code."""

import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
BUILD = ["cargo", "build", "--quiet", "--locked", "-p", "relift-coverage"]
TOOL = ["cargo", "run", "--quiet", "--locked", "-p", "relift-coverage", "--"]
TABLE = re.compile(
    r'(<!-- docgen:output crate=relift-coverage bin=relift-coverage args="guests" code=false -->\n)'
    r"(.*?)(<!-- /docgen:output -->)",
    re.S,
)


def tool(name):
    return subprocess.run([*TOOL, name], cwd=ROOT, check=True, stdout=subprocess.PIPE, text=True).stdout


def main():
    subprocess.run(BUILD, cwd=ROOT, check=True)
    tool("bars")
    table = tool("guests").strip("\n")
    readme = ROOT / "README.md"
    old = readme.read_text(encoding="utf-8")
    new, found = TABLE.subn(lambda m: f"{m[1]}{table}\n{m[3]}", old)
    if found != 1:
        sys.exit(f"README.md: expected one guest table, found {found}")
    if new != old:
        readme.write_text(new, encoding="utf-8")


if __name__ == "__main__":
    main()
