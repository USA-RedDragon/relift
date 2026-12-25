#!/usr/bin/env python3 -I
"""Random machine states for v30mz-step, N per opcode byte.

The ModRM and operand bytes after the opcode are random, and so are the
optional prefixes before it (--prefix adds one of 26 2E 36 3E F0 F2 F3 to
a third of the states). Usage:
    v30mz-gen.py [-n N] [--seed S] [--ops OP[,OP...]] [--prefix] [--irq] [--list]
with OP a hex opcode byte. Output is one JSON case per line.
"""
import json
import random
import sys

PREFIXES = [0x26, 0x2E, 0x36, 0x3E, 0xF0, 0xF2, 0xF3]
REGS = ["AX", "CX", "DX", "BX", "SP", "BP", "SI", "DI", "ES", "CS", "SS", "DS"]


def opcodes():
    return [op for op in range(256) if op not in PREFIXES]


def word(rng):
    if rng.random() < 0.2:
        return rng.choice([0, 1, 0x7F, 0x80, 0xFF, 0x7FFF, 0x8000, 0xFFFF])
    return rng.randrange(1 << 16)


def regs(rng, cs, ip, short_cx):
    r = {k: word(rng) for k in REGS}
    r["CS"] = cs
    r["IP"] = ip
    r["SP"] &= 0xFFFE
    if short_cx:
        r["CX"] = rng.randrange(5)
    r["PSW"] = rng.randrange(1 << 16) & 0x8ED5
    return r


def case(rng, op, idx, prefix):
    cs, ip = rng.randrange(1 << 16), rng.randrange(1 << 16)
    pre = [rng.choice(PREFIXES)] if prefix and rng.random() < 1 / 3 else []
    code = pre + [op] + [rng.randrange(256) for _ in range(8)]
    mem = [[((cs << 4) + ((ip + i) & 0xFFFF)) & 0xFFFFF, b] for i, b in enumerate(code)]
    rep = any(p in (0xF2, 0xF3) for p in pre)
    name = "".join(f"{p:02x}" for p in pre) + f"{op:02x}#{idx}"
    return {"name": name, "regs": regs(rng, cs, ip, rep), "mem": mem, "fill_seed": rng.randrange(1 << 32)}


def main(argv):
    n, seed, only, prefix, irq, listing = 1, 1, None, False, False, False
    i = 0
    while i < len(argv):
        a = argv[i]
        if a == "-n":
            n = int(argv[i + 1]); i += 1
        elif a == "--seed":
            seed = int(argv[i + 1]); i += 1
        elif a == "--ops":
            only = {int(x, 16) for x in argv[i + 1].split(",")}; i += 1
        elif a == "--prefix":
            prefix = True
        elif a == "--irq":
            irq = True
        elif a == "--list":
            listing = True
        else:
            sys.exit(f"unknown argument {a}")
        i += 1
    ops = [op for op in opcodes() if only is None or op in only]
    if listing:
        for op in ops:
            print(f"{op:02x}")
        return
    rng = random.Random(seed)
    if irq:
        for v in range(256):
            for k in range(n):
                cs, ip = rng.randrange(1 << 16), rng.randrange(1 << 16)
                c = {"name": f"irq{v:02x}#{k}", "regs": regs(rng, cs, ip, False), "mem": [],
                     "fill_seed": rng.randrange(1 << 32), "irq": v}
                print(json.dumps(c, separators=(",", ":")))
        return
    for op in ops:
        for k in range(n):
            print(json.dumps(case(rng, op, k, prefix), separators=(",", ":")))


main(sys.argv[1:])
