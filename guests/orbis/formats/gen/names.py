#!/usr/bin/env python3
"""Builds guests/orbis/formats/src/names.tsv, the symbol names relift can put on NIDs, from permissively licensed
upstream symbol lists pinned in sources.txt (fetched by fetch.sh) and from the names the runtime implements
(runtime/guests/orbis/hle_names.txt). Only names are written; every NID is computed from its name at run time.
`--check` exits 1 when the committed table differs."""

import ast
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[4]
TABLE = ROOT / "guests/orbis/formats/src/names.tsv"
HLE = ROOT / "runtime/guests/orbis/hle_names.txt"
IDENT = re.compile(r"^[A-Za-z_][A-Za-z0-9_$.]*$")


def symbol_map(text):
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    out = []
    for line in text.splitlines():
        line = line.split("#", 1)[0].strip()
        if not line.endswith(";") or "{" in line or "}" in line:
            continue
        name = line[:-1].strip()
        if name not in ("local:", "global:") and IDENT.match(name):
            out.append(name)
    return out


def abilist(text):
    out = []
    for line in text.splitlines():
        line = line.strip()
        if not line.startswith("{"):
            continue
        row = ast.literal_eval(line)
        if row.get("is_defined") and row.get("type") in ("FUNC", "OBJECT"):
            out.append(row["name"])
    return out


def darwin_exp(text):
    out = []
    for line in text.splitlines():
        line = line.strip()
        if line and not line.startswith("#") and line.startswith("_"):
            out.append(line[1:])
    return out


def orbatlas(text):
    return re.findall(r'^- function: "([A-Za-z_][A-Za-z0-9_]*)"', text, flags=re.M)


READERS = {"symbol-map": symbol_map, "abilist": abilist, "darwin-exp": darwin_exp, "orbatlas": orbatlas}


def sources():
    for line in (Path(__file__).parent / "sources.txt").read_text().splitlines():
        if line.strip() and not line.startswith("#"):
            source, kind, _repo, _rev, path, _sum = line.split()
            yield source, kind, path


def render(dest):
    names = {}
    for source, kind, path in sources():
        if kind == "license":
            continue
        for n in READERS[kind]((Path(dest) / source / path).read_text(errors="replace")):
            names.setdefault(n, set()).add(source)
    for n in HLE.read_text().split():
        names.setdefault(n, set()).add("relift")
    rows = [f"{n}\t{','.join(sorted(s))}" for n, s in sorted(names.items())]
    return "\n".join(rows) + "\n"


def main():
    if len(sys.argv) not in (2, 3) or (len(sys.argv) == 3 and sys.argv[2] != "--check"):
        print("usage: guests/orbis/formats/gen/names.py DEST [--check]", file=sys.stderr)
        return 2
    text = render(sys.argv[1])
    if len(sys.argv) == 3:
        if TABLE.read_text() != text:
            print(f"{TABLE.relative_to(ROOT)} is stale; run guests/orbis/formats/gen/regen.sh", file=sys.stderr)
            return 1
        return 0
    TABLE.write_text(text)
    return 0


if __name__ == "__main__":
    sys.exit(main())
