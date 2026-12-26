import os
import re
import subprocess
import sys

CASES = [
    ("m1", 1, 48, None, False, "Model I map, keyboard, video, 37E0 latch"),
    ("m3", 3, 48, None, False, "Model III map, keyboard, E0/E4/EC latches, F4 wait, motor NMI"),
    ("m3video", 3, 48, None, False, "Model III 64/32 columns, alternate set, port FF"),
    ("m4video", 4, 64, None, False, "Model 4 pages, 80x24, inverse, CRTC start"),
    ("m4rtc", 4, 64, None, False, "Model 4 heartbeat at 2 and 4 MHz"),
    ("m4map64", 4, 64, None, False, "Model 4 OPREG maps with 64K"),
    ("l1cas", 1, 16, "250", True, "Level I 250 baud tape"),
    ("m1cas", 1, 48, "500", False, "Model I 500 baud tape"),
    ("m3cas500", 3, 48, "500", False, "Model III 500 baud tape"),
    ("m3cas", 3, 48, "1500", False, "Model III 1500 baud tape and interrupts"),
]
POLL_LIMIT = {"m1cas": 400000000, "m3cas500": 400000000}
STRIDE = 111


def frame_hash(rows, w):
    h = 0xCBF29CE484222325
    for row in rows:
        for x in range(w):
            v = (int(row[x // 4], 16) >> (3 - x % 4)) & 1
            h ^= v
            h = (h * 0x100000001B3) & 0xFFFFFFFFFFFFFFFF
    return h


def condense(name, path):
    lines = open(path).read().split("\n")
    out = []
    i = 0
    limit = POLL_LIMIT.get(name)
    while i < len(lines):
        line = lines[i]
        i += 1
        if not line or line.startswith(("I ", "X ", "N ", "TOW", "TIR", "TMR", "TMW", "LOAD", "CFG")):
            continue
        if line.startswith("P "):
            _, ns, w, h = line.split()
            w, h = int(w), int(h)
            out.append("PH %s %d %d %016x" % (ns, w, h, frame_hash(lines[i:i + h], w)))
            i += h
            continue
        if line.startswith("MRANGE ") and name == "m4map64":
            _, ns, a, b, stride, data = line.split()
            a, b, stride = int(a, 16), int(b, 16), int(stride, 16)
            vals = [data[2 * k:2 * k + 2] for k in range((b - a) // stride + 1)]
            step = stride * STRIDE
            keep = vals[::STRIDE]
            last = a + step * (len(keep) - 1)
            out.append("MRANGE %s %04X %04X %X %s" % (ns, a, last, step, "".join(keep)))
            lo, hi = 0x37E0 - a, 0x37EF - a
            dense = [(a + k * stride, vals[k]) for k in range(len(vals)) if lo <= k * stride <= hi]
            if dense:
                out.append("MRANGE %s %04X %04X %X %s" % (ns, dense[0][0], dense[-1][0], stride,
                                                          "".join(v for _, v in dense)))
            continue
        if line.startswith("POLL ") and limit:
            parts = line.split()
            start = int(parts[1])
            parts[2] = str(limit)
            out.append(" ".join(parts))
            while i < len(lines) and lines[i].startswith("E "):
                if int(lines[i].split()[1]) <= start + limit:
                    out.append(lines[i])
                i += 1
            continue
        out.append(line)
    return out


def counts(replay, case, pin_path, cas_path):
    name, model, ram, kind, level1, _ = case
    env = dict(os.environ, REPLAY_PRINT="0", REPLAY_TOLERANCE_NS="90703" if kind else "0")
    cmd = [replay, str(model), str(ram), pin_path] + ([cas_path] if kind else []) + (["level1"] if level1 else [])
    text = subprocess.run(cmd, env=env, capture_output=True, text=True).stdout
    res = {}
    for m in re.finditer(r"^T (.+?) (\d+) differ (\d+)$", text, re.M):
        res[m.group(1)] = (int(m.group(2)), int(m.group(3)))
    return res


def c_str(s):
    return '"' + s.replace("\\", "\\\\").replace('"', '\\"') + '"'


def main():
    log_dir, replay, out_h = sys.argv[1:4]
    here = os.path.dirname(os.path.abspath(__file__))
    body = []
    table = []
    for case in CASES:
        name, model, ram, kind, level1, what = case
        pin = condense(name, os.path.join(log_dir, name + ".txt"))
        pin_path = os.path.join(log_dir, name + ".pin.txt")
        with open(pin_path, "w") as f:
            f.write("\n".join(pin) + "\n")
        cas_path = os.path.join(log_dir, name + ".cas")
        if kind:
            subprocess.run([sys.executable, "-I", os.path.join(here, "gen_cas.py"), kind, cas_path], check=True)
        c = counts(replay, case, pin_path, cas_path)
        n = [c.get(k, (0, 0)) for k in ("reads", "latch fields", "edges", "pixels", "frames")]
        body.append("static const char *const rl_trs80_oracle_%s[] = {" % name)
        for line in pin:
            body.append("    %s," % c_str(line))
        body.append("};")
        table.append("    {%s, %s, %d, %d, %s, %s, rl_trs80_oracle_%s, sizeof rl_trs80_oracle_%s / sizeof(char *),"
                     % (c_str(name), c_str(what), model, ram, c_str(kind or ""), "true" if level1 else "false", name,
                      name))
        table.append("     {%s}, {%s}}," % (", ".join(str(x[0]) for x in n), ", ".join(str(x[1]) for x in n)))
        print(name, n, len(pin), "lines")
    head = [
        "/**",
        " * @file oracle_cases.h",
        " * @brief MAME TRS-80 oracle logs (trs80.cpp and trs80m3.cpp at",
        " * a8572262e9) pinned for oracle_test.c, with the counts relift is",
        " * known to agree on and to differ in; written by",
        " * check/oracle/mame/trs80/gen_test.py, do not edit.",
        " */",
        "#ifndef RELIFT_TRS80_ORACLE_CASES_H",
        "#define RELIFT_TRS80_ORACLE_CASES_H",
        "",
        "#include <stdbool.h>",
        "#include <stddef.h>",
        "",
        "typedef struct {",
        "    const char *name, *what;",
        "    int model, ram_kb;",
        "    const char *cas;",
        "    bool level1;",
        "    const char *const *lines;",
        "    size_t count;",
        "    unsigned n[5], diff[5];",
        "} rl_trs80_oracle_case;",
        "",
    ]
    tail = ["", "static const rl_trs80_oracle_case rl_trs80_oracle_cases[] = {"] + table + ["};", "", "#endif", ""]
    with open(out_h, "w") as f:
        f.write("\n".join(head + body + tail))


main()
