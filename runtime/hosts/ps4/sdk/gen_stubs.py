#!/usr/bin/env python3
"""Generate the stub import libraries relift's PS4 programs link against.

usage: gen_stubs.py IMPORTS OUTDIR [--clang clang] [--lld ld.lld]

IMPORTS holds one "<library> <symbol>" per line ('#' starts a comment). For every library the
script writes OUTDIR/<library>.so: a shared object with that soname that defines each listed
symbol as a function, so a link against it records DT_NEEDED <library>.so and leaves the
symbols undefined in the program's dynamic table, exactly as a link against the console's own
module would. The bodies are never run.
"""
import argparse
import re
import subprocess
import sys
from pathlib import Path

TARGET = "x86_64-pc-freebsd12-elf"
SYMBOL = re.compile(r"^(nid:[A-Za-z0-9+\-]{11}|[A-Za-z_][A-Za-z0-9_]*)$")
LIBRARY = re.compile(r"^lib[A-Za-z0-9_]+$")


def parse(text):
    libs = {}
    for number, line in enumerate(text.splitlines(), 1):
        line = line.split("#", 1)[0].strip()
        if not line:
            continue
        fields = line.split()
        if len(fields) != 2 or not LIBRARY.match(fields[0]) or not SYMBOL.match(fields[1]):
            raise SystemExit(f"imports line {number}: expected '<library> <symbol>', got {line!r}")
        libs.setdefault(fields[0], [])
        if fields[1] in libs[fields[0]]:
            raise SystemExit(f"imports line {number}: {fields[1]} listed twice in {fields[0]}")
        libs[fields[0]].append(fields[1])
    return libs


def symbol_name(token):
    return token[4:] if token.startswith("nid:") else token


def assembly(symbols):
    out = [".text"]
    for token in symbols:
        name = symbol_name(token)
        out += [f".globl {name}", f".type {name},@function", ".p2align 4", f"{name}:", "    ud2"]
        out.append(f".size {name}, . - {name}")
    out.append('.section .note.GNU-stack,"",@progbits')
    return "\n".join(out) + "\n"


def build(libs, outdir, clang, lld):
    outdir.mkdir(parents=True, exist_ok=True)
    for library, symbols in sorted(libs.items()):
        source = outdir / f"{library}.S"
        obj = outdir / f"{library}.o"
        source.write_text(assembly(symbols))
        subprocess.run([clang, f"--target={TARGET}", "-c", str(source), "-o", str(obj)], check=True)
        subprocess.run([lld, "-shared", "-m", "elf_x86_64", "-soname", f"{library}.so", "-z",
                        "max-page-size=0x4000", "--no-undefined", "-o", str(outdir / f"{library}.so"), str(obj)],
                       check=True)
        source.unlink()
        obj.unlink()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("imports", type=Path)
    parser.add_argument("outdir", type=Path)
    parser.add_argument("--clang", default="clang")
    parser.add_argument("--lld", default="ld.lld")
    args = parser.parse_args()
    libs = parse(args.imports.read_text())
    build(libs, args.outdir, args.clang, args.lld)
    for library, symbols in sorted(libs.items()):
        print(f"{library}.so: {len(symbols)} symbols")


if __name__ == "__main__":
    sys.exit(main())
