#!/usr/bin/env python3
"""Pin ep128emu's DAVE output as relift regression cases.

Reads ep-step scripts and the matching dave-step outputs (one DIR/NAME.txt
and OUT/NAME.ep128emu per case) and writes a C header for
runtime/guests/enterprise/tests/oracle_test.c: each case's port writes and
reads, its end T-state, and two FNV-1a 64 hashes of ep128emu's output, one
over every 16 T-state sound tick's (left, right, IRQ) and one over the
values read.

usage: gen-cases.py SCRIPTS OUT HEADER NAME[:END]... nick_NAME:SEED...

A nick_ case keeps the script's line parameter table (video RAM 0-3FF), its
port writes, the seed of its 0xB000 pattern bytes at 4000, and a hash of
every scanline ep128emu's NICK drew.
"""
import sys

FNV = 0xcbf29ce484222325
PRIME = 0x100000001b3


def fnv(h, b):
    h ^= b
    return (h * PRIME) & (2 ** 64 - 1)


def case(scripts, out, name, end):
    ops = []
    stop = None
    for ln in open(f"{scripts}/{name}.txt"):
        p = ln.split("#")[0].split()
        if not p:
            continue
        if p[0] == "e":
            stop = int(p[1])
            break
        t = int(p[1])
        if end is not None and t > end:
            break
        if p[0] == "o":
            ops.append((t, 0, int(p[2], 16), int(p[3], 16)))
        elif p[0] == "i":
            ops.append((t, 1, int(p[2], 16), 0))
    if end is None:
        end = stop
    end = end // 16 * 16
    dac, irq, reads = [], [], []
    for ln in open(f"{out}/{name}.ep128emu"):
        p = ln.split()
        if p[0] == "dac":
            dac.append((int(p[1]), int(p[2]), int(p[3])))
        elif p[0] == "irq":
            irq.append((int(p[1]), int(p[2])))
        elif p[0] == "in" and int(p[1]) <= end:
            reads.append(int(p[3], 16))
    h = FNV
    di = ii = 0
    l = r = q = 0
    for t in range(16, end + 1, 16):
        while di < len(dac) and dac[di][0] <= t:
            _, l, r = dac[di]
            di += 1
        while ii < len(irq) and irq[ii][0] <= t:
            q = irq[ii][1]
            ii += 1
        for b in (l, r, q):
            h = fnv(h, b)
    hr = FNV
    for v in reads:
        hr = fnv(hr, v)
    return ops, end, h, hr, len(reads)


def nick_case(scripts, out, name, seed):
    lpt = bytearray(0x400)
    writes = []
    for ln in open(f"{scripts}/{name}.txt"):
        p = ln.split()
        if p and p[0] == "v" and int(p[1], 16) < 0x400:
            a = int(p[1], 16)
            for i, b in enumerate(p[2:]):
                lpt[a + i] = int(b, 16)
        elif p and p[0] == "o":
            writes.append((int(p[2], 16), int(p[3], 16)))
    h = FNV
    n = 0
    for ln in open(f"{out}/{name}.ep128emu"):
        p = ln.split()
        if p[0] != "line":
            continue
        for b in bytes.fromhex(p[3]):
            h = fnv(h, b)
        n += 1
    return lpt, writes, seed, h, n


def main():
    scripts, out, header = sys.argv[1:4]
    cases = []
    nicks = []
    for arg in sys.argv[4:]:
        name, _, end = arg.partition(":")
        if name.startswith("nick_"):
            nicks.append((name,) + nick_case(scripts, out, name, int(end)))
            continue
        cases.append((name,) + case(scripts, out, name, int(end) if end else None))
    w = []
    w.append("/**\n * @file oracle_cases.h\n * @brief ep128emu's DAVE output pinned for oracle_test.c, written by\n"
             " * check/oracle/ep128emu/gen-cases.py; do not edit.\n */")
    w.append("#ifndef RELIFT_EP_ORACLE_CASES_H\n#define RELIFT_EP_ORACLE_CASES_H\n\n#include <stdint.h>\n")
    w.append("typedef struct {\n    uint32_t t;\n    uint8_t read, port, value;\n} rl_ep_oracle_op;\n")
    w.append("typedef struct {\n    const char *name;\n    const rl_ep_oracle_op *ops;\n    unsigned n_ops;\n"
             "    uint32_t end;\n    uint64_t ticks_hash, reads_hash;\n    unsigned n_reads;\n} rl_ep_oracle_case;\n")
    for name, ops, end, h, hr, nr in cases:
        w.append(f"static const rl_ep_oracle_op ops_{name}[] = {{")
        items = [f"{{{t}u, {rd}, 0x{port:02X}, 0x{val:02X}}}," for t, rd, port, val in ops]
        line = "   "
        for it in items:
            if len(line) + 1 + len(it) > 110:
                w.append(line)
                line = "   "
            line += " " + it
        if line.strip():
            w.append(line)
        w.append("};\n")
    w.append("static const rl_ep_oracle_case oracle_cases[] = {")
    for name, ops, end, h, hr, nr in cases:
        w.append(f"    {{\"{name}\", ops_{name}, {len(ops)}u, {end}u, 0x{h:016X}u, 0x{hr:016X}u, {nr}u}},")
    w.append("};\n")
    w.append("typedef struct {\n    const char *name;\n    uint8_t lpt[0x400];\n    uint8_t writes[8][2];\n"
             "    unsigned n_writes;\n    uint32_t seed;\n    uint64_t lines_hash;\n    unsigned lines;\n} rl_ep_oracle_nick;\n")
    w.append("static const rl_ep_oracle_nick oracle_nick[] = {")
    for name, lpt, writes, seed, h, n in nicks:
        w.append(f"    {{\"{name}\",\n     {{")
        for i in range(0, len(lpt), 24):
            w.append("      " + " ".join(f"0x{b:02X}," for b in lpt[i:i + 24]))
        w.append("     },")
        w.append("     {" + " ".join(f"{{0x{p:02X}, 0x{v:02X}}}," for p, v in writes) + "},")
        w.append(f"     {len(writes)}u, {seed}u, 0x{h:016X}u, {n}u}},")
    w.append("};\n\n#endif")
    with open(header, "w") as f:
        f.write("\n".join(w) + "\n")


if __name__ == "__main__":
    sys.exit(main())
