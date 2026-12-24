#!/usr/bin/env python3 -I
"""Random machine states for tlcs900h-step, N per opcode form.

A form is the opcode prefix byte plus the second opcode byte (single-byte
opcodes 0x00-0x7f and 0xf8-0xff are forms of their own). The operand bytes
after the form are random. Usage:
    tlcs900h-gen.py [-n N] [--seed S] [--forms PFX[,PFX...]] [--limit M] [--list]
with PFX a hex prefix byte such as c7 or e3. Output is one JSON case per line.
"""
import json
import random
import sys

BANKS = ["XWA", "XBC", "XDE", "XHL"]
SINGLE = list(range(0x00, 0x80)) + list(range(0xF8, 0x100))
PREFIX2 = (
    list(range(0x80, 0xC0))
    + [0xC0, 0xC1, 0xC2, 0xC3, 0xC4, 0xC5, 0xC7]
    + list(range(0xC8, 0xD0))
    + [0xD0, 0xD1, 0xD2, 0xD3, 0xD4, 0xD5, 0xD7]
    + [0xE0, 0xE1, 0xE2, 0xE3, 0xE4, 0xE5, 0xE7]
    + [0xF0, 0xF1, 0xF2, 0xF3, 0xF4, 0xF5]
)


def forms():
    out = [(op, None) for op in SINGLE]
    out += [(p, s) for p in PREFIX2 for s in range(256)]
    return out


def pointer(rng):
    kind = rng.randrange(4)
    if kind == 0:
        return rng.randrange(0x1000, 0x2000)
    if kind == 1:
        return rng.randrange(0, 1 << 24)
    if kind == 2:
        return rng.randrange(1 << 32)
    return rng.choice([0, 1, 0xFF, 0xFFFF, 0xFFFFFF, 0xFFFFFFFF, 0x80000000, 0x7FFFFFFF])


def value(rng):
    k = rng.randrange(5)
    if k == 0:
        return rng.choice([0, 1, 0xFF, 0x80, 0x7F, 0xFFFF, 0x8000, 0x7FFF, 0xFFFFFFFF, 0x80000000, 0x7FFFFFFF])
    return rng.randrange(1 << 32)


def case(rng, form, idx):
    op, sub = form
    pc = rng.randrange(0x100, 0xFF0000) & ~1 if rng.random() < 0.5 else rng.randrange(0x100, 0xFF0000)
    regs = {}
    for b in range(4):
        for r in BANKS:
            regs[f"{r}{b}"] = value(rng)
    for r in ("XIX", "XIY", "XIZ"):
        regs[r] = pointer(rng)
    regs["XSP"] = rng.randrange(0x2000, 0xFF0000)
    regs["PC"] = pc
    rfp = rng.randrange(4)
    iff = rng.randrange(8)
    flags = rng.randrange(256) & 0xD7
    regs["SR"] = 0x8800 | (iff << 12) | (rfp << 8) | flags
    regs["FP"] = rng.randrange(256) & 0xD7
    for n in range(4):
        regs[f"DMAS{n}"] = rng.randrange(1 << 24)
        regs[f"DMAD{n}"] = rng.randrange(1 << 24)
        regs[f"DMAC{n}"] = rng.randrange(1 << 16)
        regs[f"DMAM{n}"] = rng.randrange(1 << 16)
    regs["INTNEST"] = rng.randrange(1 << 16)
    code = [op] + ([sub] if sub is not None else [])
    code += [rng.randrange(256) for _ in range(8)]
    mem = [[(pc + i) & 0xFFFFFF, b] for i, b in enumerate(code)]
    name = f"{op:02x}" + ("" if sub is None else f"/{sub:02x}") + f"#{idx}"
    return {"name": name, "regs": regs, "mem": mem, "fill_seed": rng.randrange(1 << 32)}


def main(argv):
    n, seed, only, limit, listing = 1, 1, None, None, False
    i = 0
    while i < len(argv):
        a = argv[i]
        if a == "-n":
            n = int(argv[i + 1]); i += 1
        elif a == "--seed":
            seed = int(argv[i + 1]); i += 1
        elif a == "--forms":
            only = {int(x, 16) for x in argv[i + 1].split(",")}; i += 1
        elif a == "--limit":
            limit = int(argv[i + 1]); i += 1
        elif a == "--list":
            listing = True
        else:
            sys.exit(f"unknown argument {a}")
        i += 1
    fs = [f for f in forms() if only is None or f[0] in only]
    if listing:
        for op, sub in fs:
            print(f"{op:02x}" + ("" if sub is None else f"/{sub:02x}"))
        return
    rng = random.Random(seed)
    emitted = 0
    for form in fs:
        for k in range(n):
            if limit is not None and emitted >= limit:
                return
            print(json.dumps(case(rng, form, k), separators=(",", ":")))
            emitted += 1


main(sys.argv[1:])
