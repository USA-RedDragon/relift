#!/usr/bin/env python3
"""Pin SimCoupe's ASIC behaviour as relift regression cases.

Reads the traces of a run.sh run (DIR/out/NAME.trace) and writes a C header
for runtime/guests/samcoupe/tests/asic_oracle_test.c. A whole trace is too
big to commit, so per program it keeps: every OUT; the memory the program
wrote, as runs of addresses whose byte is (low ^ high ^ k) of the address,
applied at the time of the program's last write that changed a byte; the first 400 INs
after that time with SimCoupe's values; and a spread sample of the memory
wait states (every 97th distinct T-state and 16K section) and I/O wait
states (every 13th) SimCoupe gave; and the first 400 beeper edges (time,
level in the value field). T-states are on relift's clock (OFFSET
added).

usage: gen-cases.py RUNDIR HEADER OFFSET NAME...
"""
import sys

FNV = 0xcbf29ce484222325
PRIME = 0x100000001b3
FRAME_T = 384 * 312


def fnv(h, b):
    h ^= b & 0xFF
    return (h * PRIME) & (2 ** 64 - 1)


def fnv32(h, v):
    for k in range(4):
        h = fnv(h, v >> (8 * k))
    return h


def case(run, name, off):
    outs, ins, beeps = [], [], []
    mem = {}
    iow = {}
    frames = []
    writes = {}
    for ln in open(f"{run}/out/{name}.trace"):
        p = ln.split()
        k = p[0]
        if k == "f":
            frames.append(int(p[1]))
            continue
        if k == "e":
            continue
        if k == "b":
            beeps.append((int(p[1]) + off, int(p[2])))
            continue
        t = int(p[1]) + off
        a = int(p[2], 16)
        v = int(p[3], 16) if k in "oiW" else int(p[3])
        if k == "o":
            outs.append((t, a, v))
        elif k == "i":
            ins.append((t, a, v))
        elif k == "W":
            if a not in writes or writes[a][1] != v:
                writes[a] = (t, v)
        elif k == "m":
            mem[(t, a >> 14)] = v
        elif k == "w":
            iow[t] = v
    return outs, ins, mem, iow, writes, beeps[:400]


def main():
    run, header, off = sys.argv[1], sys.argv[2], int(sys.argv[3])
    names = sys.argv[4:]
    out = [
        "/**",
        " * @file asic_oracle_cases.h",
        " * @brief SimCoupe's ASIC timing and port values pinned for",
        " * asic_oracle_test.c, written by check/oracle/simcoupe/gen-cases.py; do",
        " * not edit.",
        " */",
        "#ifndef RELIFT_SAM_ASIC_ORACLE_CASES_H",
        "#define RELIFT_SAM_ASIC_ORACLE_CASES_H",
        "",
        "#include <stdint.h>",
        "",
        "typedef struct {",
        "    uint32_t t;",
        "    uint16_t port;",
        "    uint8_t value;",
        "} rl_sam_oracle_io;",
        "",
        "typedef struct {",
        "    uint32_t t;",
        "    uint8_t section, wait;",
        "} rl_sam_oracle_wait;",
        "",
        "typedef struct {",
        "    uint16_t from;",
        "    uint32_t to;",
        "    uint8_t k;",
        "} rl_sam_oracle_fill;",
        "",
        "typedef struct {",
        "    const char *name;",
        "    const rl_sam_oracle_io *outs;",
        "    unsigned n_outs;",
        "    const rl_sam_oracle_io *ins;",
        "    unsigned n_ins;",
        "    const rl_sam_oracle_wait *waits;",
        "    unsigned n_waits;",
        "    const rl_sam_oracle_fill *fills;",
        "    unsigned n_fills;",
        "    uint32_t fill_t;",
        "    const rl_sam_oracle_io *beeps;",
        "    unsigned n_beeps;",
        "} rl_sam_oracle_case;",
        "",
    ]
    rows = []
    for name in names:
        outs, ins, mem, iow, writes, beeps = case(run, name, off)
        last_w = max((t for t, v in writes.values()), default=0)
        ins = [x for x in ins if x[0] > last_w][:400]
        runs = []
        for a in sorted(writes):
            k = writes[a][1] ^ (a & 0xFF) ^ (a >> 8)
            if runs and runs[-1][1] == a and runs[-1][2] == k:
                runs[-1][1] = a + 1
            else:
                runs.append([a, a + 1, k])
        sample = sorted(mem.items())[::97][:600]
        iosample = sorted(iow.items())[::13][:200]
        waits = [(t, s, w) for (t, s), w in sample] + [(t, 0xFF, w) for t, w in iosample]
        waits.sort()

        def block(typ, label, cells):
            out.append(f"static const {typ} {label}[] = {{")
            line = "   "
            for c in cells:
                if len(line) + len(c) + 2 > 116:
                    out.append(line.rstrip())
                    line = "   "
                line += " " + c + ","
            out.append(line.rstrip())
            out.append("};")
            out.append("")

        block("rl_sam_oracle_io", f"outs_{name}", [f"{{{t}u, 0x{a:04X}, 0x{v:02X}}}" for t, a, v in outs])
        block("rl_sam_oracle_io", f"ins_{name}", [f"{{{t}u, 0x{a:04X}, 0x{v:02X}}}" for t, a, v in ins] or ["{0u, 0, 0}"])
        block("rl_sam_oracle_wait", f"waits_{name}", [f"{{{t}u, {s}, {w}}}" for t, s, w in waits])
        block("rl_sam_oracle_fill", f"fills_{name}", [f"{{0x{a:04X}, 0x{b:05X}, 0x{k:02X}}}" for a, b, k in runs] or ["{0, 0, 0}"])
        block("rl_sam_oracle_io", f"beeps_{name}", [f"{{{t}u, 0, {v}}}" for t, v in beeps] or ["{0u, 0, 0}"])
        rows.append(f'    {{"{name}", outs_{name}, {len(outs)}u, ins_{name}, {len(ins)}u, waits_{name}, {len(waits)}u, fills_{name}, {len(runs)}u, {last_w}u, beeps_{name}, {len(beeps)}u}},')
    out.append("static const rl_sam_oracle_case sam_oracle_cases[] = {")
    out.extend(rows)
    out.append("};")
    out.append("")
    out.append("#endif")
    with open(header, "w") as f:
        f.write("\n".join(out) + "\n")


if __name__ == "__main__":
    main()
