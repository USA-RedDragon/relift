import sys

OPS = {
    "t": "OP_T",
    "w": "OP_W",
    "r": "OP_R",
    "rc": "OP_RC",
    "mw": "OP_MW",
    "mr": "OP_MR",
    "mfill": "OP_MFILL",
    "mdump": "OP_MDUMP",
    "park": "OP_PARK",
    "cpu": "OP_CPU",
    "lines": "OP_LINES",
    "kbprog": "OP_KBPROG",
}

PIC, PIT, DMA, PPI, IRQ, NONE = 1, 2, 3, 4, 5, 0


def num(x):
    return int(x, 0)


def tag_io(kind, cpu, port):
    if kind == "irq":
        return IRQ if port in (0x20, 0x21) else NONE
    if kind == "xt":
        if port < 0x10 or 0x80 <= port < 0x90:
            return DMA
        if port in (0x20, 0x21):
            return PIC
        if 0x40 <= port <= 0x43 or port == 0x62:
            return PIT
        return NONE
    if port in (0x10, 0x11):
        return PIC
    return PPI


def load(scenario, results):
    steps = []
    with open(scenario) as f:
        sc = [l.split() for l in f if l.strip() and not l.startswith("#")]
    rs = {}
    for l in open(results):
        if l.startswith("#") or not l.strip():
            continue
        w = l.split()
        rs[int(w[0])] = w
    idx = 0
    cpu = 0
    for words in sc:
        op = words[0]
        if op == "note":
            continue
        if op == "cpu":
            cpu = 0 if words[1] == ":maincpu" else 1
            steps.append((op, 0, cpu, 0, 0, 0, NONE))
            continue
        if op == "park":
            steps.append((op, 2 if words[1] == "z80" else (1 if words[2] == "sti" else 0), 0, 0, 0, 0, NONE))
            continue
        idx += 1
        if idx not in rs:
            raise SystemExit(f"no result for step {idx}: {words}")
        r = rs[idx]
        if op in ("tk", "align"):
            op = "t"
            words = ["t", "0"]
        if op in ("item", "kbpc"):
            continue
        if r[1] != op:
            raise SystemExit(f"step {idx} mismatch {r[1]} vs {op}")
        t = int(r[4])
        if op == "t":
            steps.append((op, 0, 0, 0, 0, t, NONE))
        elif op == "w":
            steps.append((op, num(words[1]), num(words[2]), 0, 0, t, tag_io(KIND, cpu, num(words[1]))))
        elif op == "r":
            mask = num(words[2]) if len(words) > 2 else 0xFF
            steps.append((op, num(words[1]), num(r[3]), mask, 0, t, tag_io(KIND, cpu, num(words[1]))))
        elif op == "rc":
            ch, rw, period = num(words[1]), num(words[2]), num(words[3])
            steps.append((op, ch, num(r[3]), (rw << 24) | period, 0, t, PIT))
        elif op == "lines":
            steps.append((op, num(r[2]), num(r[3]), 0, 0, t, IRQ))
        elif op == "kbprog":
            steps.append((op, num(words[1]), 0, 0, 0, t, NONE))
        elif op == "mw":
            steps.append((op, num(words[1]), num(words[2]), 0, 0, t, NONE))
        elif op == "mr":
            steps.append((op, num(words[1]), num(r[3]), 0xFF, 0, t, IRQ if KIND == "irq" else PIC))
        elif op == "mfill":
            steps.append((op, num(words[1]), num(words[2]), num(words[3]), 0, t, NONE))
        elif op == "mdump":
            steps.append((op, num(words[1]), r[3], num(words[2]), 0, t, DMA))
    return steps


def main():
    global KIND
    KIND, scenario, results, out = sys.argv[1:5]
    steps = load(scenario, results)
    pool = []
    lines = []
    for op, a, b, c, d, t, tag in steps:
        if op == "mdump":
            data = bytes.fromhex(b)
            off = len(pool)
            pool.extend(data)
            b = off
        lines.append(f"    {{ {OPS[op]}, {tag}, {a}u, {b}u, {c}u, {t}ull }},")
    with open(out, "w") as f:
        f.write(f"static const rl_oracle_step {KIND}_steps[] = {{\n")
        f.write("\n".join(lines))
        f.write("\n};\n")
        f.write(f"static const unsigned {KIND}_step_count = {len(steps)};\n")
        f.write(f"static const uint8_t {KIND}_pool[] = {{\n")
        for i in range(0, len(pool), 24):
            f.write("    " + ", ".join(str(x) for x in pool[i : i + 24]) + ",\n")
        if not pool:
            f.write("    0,\n")
        f.write("};\n")


main()
