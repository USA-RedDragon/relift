import sys


def parse_scenario(path):
    steps = []
    for line in open(path):
        w = line.split()
        if not w:
            continue
        kind = w[0]
        data = None
        if kind == "wr":
            data = w[1]
            cmd = [int(x, 16) for x in w[2:]]
        else:
            cmd = [int(x, 16) for x in w[1:]]
        steps.append((kind, cmd, data))
    return steps


def parse_results(path):
    out = []
    motor = None
    for line in open(path):
        w = line.split()
        if not w or not w[0].isdigit():
            continue
        kind = w[1]
        rest = line.split(None, 2)[2].rstrip("\n")
        rest, _, t = (" " + rest).rpartition(" t=")
        rest = rest[1:]
        if kind == "motor":
            motor = int(t)
            continue
        out.append((kind, rest, int(t)))
    if motor is None:
        raise SystemExit(f"{path}: no motor line")
    return motor, out


KINDS = {"drain": 0, "spec": 1, "sis": 2, "cmd": 3, "seek": 4, "rd": 5, "wr": 6, "cal": 7}


def data_spec(spec):
    if spec is None:
        return "0, 0, 0, 0, NULL"
    kind, _, rest = spec.partition(":")
    args = rest.split(":") if rest else []
    if kind == "lin":
        return f"1, {int(args[0])}, 0, 0, NULL"
    if kind == "pat":
        return f"2, {int(args[1])}, {int(args[0])}, 0, NULL"
    if kind == "patflip":
        return f"3, {int(args[1])}, {int(args[0])}, {int(args[2])}, NULL"
    if kind == "ids":
        raw = "".join(args[0].split(","))
        bs = ", ".join(f"0x{raw[i:i + 2]}" for i in range(0, len(raw), 2))
        return f"4, {len(raw) // 2}, 0, 0, (const uint8_t[]){{{bs}}}"
    raise SystemExit(f"unknown data {spec}")


def emit(name, steps, parsed):
    motor, results = parsed
    logged = [s for s in steps if s[0] != "drain"]
    if len(logged) != len(results):
        raise SystemExit(f"{name}: {len(logged)} logged steps, {len(results)} results")
    lines = [f"static const uint64_t {name}_motor_ns = {motor}u;", f"static const oracle_step {name}[] = {{"]
    ri = 0
    for kind, cmd, data in steps:
        want = "NULL"
        at = results[ri][2] if ri < len(results) else 0
        if kind != "drain":
            rk, rest, at = results[ri]
            ri += 1
            if rk != kind:
                raise SystemExit(f"{name}: step kind {kind} vs result {rk}")
            want = '"' + rest + '"'
        cb = ", ".join(f"0x{b:02X}" for b in cmd) or "0"
        lines.append(
            f"    {{{KINDS[kind]}, {len(cmd)}, {{{cb}}}, {data_spec(data)}, {want}, {at}u}},"
        )
    lines.append("};")
    return "\n".join(lines)


def main():
    scen, res, scen_wp, res_wp, out = sys.argv[1:6]
    body = [
        emit("main_steps", parse_scenario(scen), parse_results(res)),
        emit("wp_steps", parse_scenario(scen_wp), parse_results(res_wp)),
    ]
    head = (
        "/**\n"
        " * @file upd765_mame_steps.h\n"
        " * @brief The uPD765 oracle scenario and what unmodified MAME answered\n"
        " * (check/oracle/mame/upd765: gen_test.py from scenario.txt,\n"
        " * scenario-wp.txt and MAME's results/main.txt and results/wp.txt).\n"
        " */\n"
    )
    open(out, "w").write(head + "\n\n".join(body) + "\n")


if __name__ == "__main__":
    main()
