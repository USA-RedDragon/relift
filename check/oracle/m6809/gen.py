#!/usr/bin/env python3
"""Random MC6809 SingleStepTests-style cases for m6809-step.

gen.py [--lst m6809.lst] [--step m6809-step] [--out DIR] [-n N] [--seed S]
       [--list] [--only FORM,...]

Forms come from the opcode tables of MAME's m6809.lst (every `case` label of
page 0, 0x10 and 0x11, the illegal ones MAME maps included), plus chained
prefixes, fall-through prefixed opcodes (a sample), interrupt entry, RESET,
CWAI and SYNC. With --step the cases run through the stepper and the output
files are complete; without it the stepper input is written.
"""
import argparse, json, os, random, re, subprocess, sys


def parse_forms(lst):
    text = open(lst).read()
    i10 = text.index("\nDISPATCH10:")
    i11 = text.index("\nDISPATCH11:")
    iend = text.index('#include "base6x09.lst"')
    sections = {0: text[:i10], 0x10: text[i10:i11], 0x11: text[i11:iend]}
    forms = {}
    for page, body in sections.items():
        for line in body.splitlines():
            if "case 0x" not in line or "%" not in line:
                continue
            ops = [int(m, 16) for m in re.findall(r"case 0x([0-9A-Fa-f]{2}):", line)]
            mode = "indexed" if "%INDEXED" in line else "other"
            if re.search(r"%DISPATCH1[01]", line):
                mode = "chain"
            for op in ops:
                forms[(page, op)] = mode
    return forms


def form_name(page, op):
    return f"{op:02x}" if page == 0 else f"{page:02x}_{op:02x}"


def fall_through(page):
    return [(page, 0x00), (page, 0x40), (page, 0xFF)]


EDGE = [0, 1, 2, 0x7F, 0x80, 0xFF, 0x7FFF, 0x8000, 0xFFFE, 0xFFFF]


def reg16(r, pc):
    k = r.random()
    if k < 0.65:
        return r.randrange(65536)
    if k < 0.8:
        return r.choice(EDGE) & 0xFFFF
    return (pc + r.randrange(-300, 300)) & 0xFFFF


def base_state(r, pc=None):
    pc = r.randrange(65536) if pc is None else pc
    return {
        "pc": pc, "s": reg16(r, pc), "u": reg16(r, pc), "x": reg16(r, pc), "y": reg16(r, pc),
        "a": r.randrange(256), "b": r.randrange(256), "dp": r.randrange(256), "cc": r.randrange(256),
    }


def ram_for(r, st, code):
    ram = {}
    for k in ("s", "u", "x", "y"):
        for d in range(-4, 5):
            ram[(st[k] + d) & 0xFFFF] = r.randrange(256)
    ram[(st["dp"] << 8 | r.randrange(256))] = r.randrange(256)
    for i, b in enumerate(code):
        ram[(st["pc"] + i) & 0xFFFF] = b
    return [[a, v] for a, v in sorted(ram.items())]


def make_case(r, name, code, irq=None, wake=None, mask_cc=None):
    st = base_state(r)
    if mask_cc:
        st["cc"] = mask_cc(st["cc"], r)
    case = {"name": name, "initial": dict(st)}
    case["initial"]["ram"] = ram_for(r, st, code)
    if irq:
        case["irq"] = irq
    if wake:
        case["wake"] = wake
    case["fill"] = r.randrange(1 << 32)
    return case


def clear(bits, p=0.8):
    return lambda cc, r: cc & ~bits if r.random() < p else cc


def build_forms(forms):
    out = []
    for (page, op) in sorted(forms):
        out.append(("op", page, op, forms[(page, op)]))
    for op in range(256):
        if (0, op) not in forms:
            out.append(("op", 0, op, "other"))
    for page in (0x10, 0x11):
        for fp, fo in fall_through(page):
            if (fp, fo) not in forms:
                out.append(("op", fp, fo, "other"))
    for nm in ("nmi", "firq", "irq", "reset"):
        out.append(("irq", nm))
    for w in ("nmi", "firq", "irq", None):
        out.append(("cwai", w))
        out.append(("sync", w))
    return out


def gen_form(spec, n, seed):
    key = "/".join(str(x) for x in spec)
    r = random.Random(f"{seed}:{key}")
    cases = []
    if spec[0] == "op":
        _, page, op, mode = spec
        for i in range(n):
            rest = [r.randrange(256) for _ in range(5)]
            if mode == "chain":
                rest[0] = r.choice([r.randrange(256), 0x10, 0x11, 0x3F, 0x86])
            code = ([page] if page else []) + [op] + rest
            cases.append(make_case(r, f"{form_name(page, op)} {i:04d}", code))
        return form_name(page, op), cases
    if spec[0] == "irq":
        nm = spec[1]
        for i in range(n):
            code = [r.randrange(256) for _ in range(6)]
            mask = {"firq": clear(0x40), "irq": clear(0x10), "nmi": None, "reset": None}[nm]
            cases.append(make_case(r, f"irq_{nm} {i:04d}", code, irq=nm, mask_cc=mask))
        return f"irq_{nm}", cases
    kind, w = spec
    opc = 0x3C if kind == "cwai" else 0x13
    fname = f"{kind}_{w or 'halt'}"
    for i in range(n):
        code = [opc] + [r.randrange(256) for _ in range(5)]
        if kind == "cwai":
            code[1] &= 0xAF if r.random() < 0.8 else 0xFF
        mask = None if kind == "cwai" else clear(0x50)
        cases.append(make_case(r, f"{fname} {i:04d}", code, wake=w, mask_cc=mask))
    return fname, cases


def run_step(step, cases):
    inp = "\n".join(json.dumps(c, separators=(",", ":")) for c in cases) + "\n"
    res = subprocess.run([step], input=inp, capture_output=True, text=True, check=True)
    return [json.loads(l) for l in res.stdout.splitlines()]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--lst", default=os.path.expanduser("~/.cache/relift/m6809-oracle/src/m6809.lst"))
    ap.add_argument("--step")
    ap.add_argument("--out", default="m6809-sst")
    ap.add_argument("-n", type=int, default=100)
    ap.add_argument("--seed", type=int, default=6809)
    ap.add_argument("--list", action="store_true")
    ap.add_argument("--only")
    a = ap.parse_args()
    forms = parse_forms(a.lst)
    specs = build_forms(forms)
    if a.list:
        for s in specs:
            if s[0] == "op":
                print(form_name(s[1], s[2]), s[3], "(default)" if (s[1], s[2]) not in forms else "")
            else:
                print("_".join(str(x) for x in s if x is not None) if s[0] == "irq" else f"{s[0]}_{s[1] or 'halt'}")
        print(f"{len(specs)} forms", file=sys.stderr)
        return
    only = set(a.only.split(",")) if a.only else None
    os.makedirs(a.out, exist_ok=True)
    total = 0
    for s in specs:
        fname, cases = gen_form(s, a.n, a.seed)
        if only and fname not in only:
            continue
        if a.step:
            cases = run_step(a.step, cases)
        with open(os.path.join(a.out, fname + ".json"), "w") as f:
            f.write("[\n" + ",\n".join(json.dumps(c, separators=(",", ":")) for c in cases) + "\n]\n")
        total += len(cases)
    print(f"{total} cases", file=sys.stderr)


main()
