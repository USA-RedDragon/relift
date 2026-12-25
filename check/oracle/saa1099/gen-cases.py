#!/usr/bin/env python3
"""Pin SAASound's SAA1099 output as relift regression cases.

Reads the scripts and SAASound outputs of a run.sh run (DIR/scripts/NAME.txt
and DIR/out/NAME.saasound) and writes a C header for
runtime/guests/samcoupe/tests/saa_oracle_test.c: each case's register
writes (sample, address or data, value), its length in samples, and an
FNV-1a 64 hash over every sample's left and right raw sums (two
little-endian 16-bit values each).

usage: gen-cases.py RUNDIR HEADER NAME...
"""
import sys

FNV = 0xcbf29ce484222325
PRIME = 0x100000001b3


def fnv(h, b):
    h ^= b
    return (h * PRIME) & (2 ** 64 - 1)


def case(run, name):
    ops = []
    end = 0
    for ln in open(f"{run}/scripts/{name}.txt"):
        p = ln.split("#")[0].split()
        if not p:
            continue
        if p[0] == "e":
            end = int(p[1])
            continue
        ops.append((int(p[1]), 1 if p[0] == "a" else 0, int(p[2], 16)))
    h = FNV
    n = 0
    for ln in open(f"{run}/out/{name}.saasound"):
        l, r = (int(x) for x in ln.split())
        for v in (l, r):
            h = fnv(fnv(h, v & 0xFF), (v >> 8) & 0xFF)
        n += 1
    assert n == end, (name, n, end)
    return ops, end, h


def main():
    run, header = sys.argv[1], sys.argv[2]
    names = sys.argv[3:]
    out = [
        "/**",
        " * @file saa_oracle_cases.h",
        " * @brief SAASound's SAA1099 output pinned for saa_oracle_test.c, written by",
        " * check/oracle/saa1099/gen-cases.py; do not edit.",
        " */",
        "#ifndef RELIFT_SAM_SAA_ORACLE_CASES_H",
        "#define RELIFT_SAM_SAA_ORACLE_CASES_H",
        "",
        "#include <stdint.h>",
        "",
        "typedef struct {",
        "    uint32_t at;",
        "    uint8_t address, value;",
        "} rl_saa_oracle_op;",
        "",
        "typedef struct {",
        "    const char *name;",
        "    const rl_saa_oracle_op *ops;",
        "    unsigned n_ops;",
        "    uint32_t samples;",
        "    uint64_t hash;",
        "} rl_saa_oracle_case;",
        "",
    ]
    rows = []
    for name in names:
        ops, end, h = case(run, name)
        cells = [f"{{{a}u, {k}, 0x{v:02X}}}" for a, k, v in ops]
        out.append(f"static const rl_saa_oracle_op saa_ops_{name}[] = {{")
        line = "   "
        for c in cells:
            if len(line) + len(c) + 2 > 116:
                out.append(line.rstrip())
                line = "   "
            line += " " + c + ","
        out.append(line.rstrip())
        out.append("};")
        out.append("")
        rows.append(f'    {{"{name}", saa_ops_{name}, {len(ops)}u, {end}u, 0x{h:016X}u}},')
    out.append("static const rl_saa_oracle_case saa_oracle_cases[] = {")
    out.extend(rows)
    out.append("};")
    out.append("")
    out.append("#endif")
    with open(header, "w") as f:
        f.write("\n".join(out) + "\n")


if __name__ == "__main__":
    main()
