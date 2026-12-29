"""Run the authored Mode 1 BRMINIT probe with local firmware only."""

import argparse
from collections import Counter
import json
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import tempfile

CASE = "buram.0x0000"
START = 0x1357
INIT = 0x49D3
DONE = 0xA55A
CART_SIZE = 0x1000
PRG_SIZE = 0x80000
SP_BASE = 0x6000
REPORT_AT = 0x1000
STOP_KINDS = {b"missed code", b"no instruction", b"bad resume"}
STOP_FIELDS = {b"kind", b"summary", b"guest layer", b"cpu", b"cpu id", b"target", b"at", b"site"}
TABLE_STOPS = {b"Sub call table unresolved": "unresolved", b"Sub call table changed": "changed"}


def address_of(field):
    match = re.fullmatch(rb"0x([0-9a-fA-F]{1,16})(?:[ \t].*)?", field)
    return int(match[1], 16) if match else None


def address_region(cpu, address):
    if address is None or cpu not in (b"0", b"2"):
        return "unknown"
    if cpu == b"2":
        if address < PRG_SIZE:
            return "PRG-RAM"
        return "word RAM" if address < 0x0E0000 else "unmapped"
    if 0xE00000 <= address < 0x1000000:
        return "work RAM"
    if address < CART_SIZE + PRG_SIZE:
        return "cartridge"
    if 0x400000 <= address < 0x800000:
        offset = address & 0x23FFFF
        if offset < 0x020000:
            return "BIOS ROM"
        if offset < 0x040000:
            return "PRG-RAM"
        if offset < 0x240000:
            return "word RAM"
    return "unmapped"


def sub_prg_labels(target, flags):
    if len(flags) == PRG_SIZE and flags[target] <= 7:
        bits = flags[target]
        recovered = "present" if bits & 1 else "absent"
        analysis = "function start" if bits & 4 else "instruction only" if bits & 2 else "nothing"
        outside_module = "retained upload" if bits & 1 else "outside upload"
    else:
        recovered = analysis = outside_module = "unavailable"
    if target < SP_BASE:
        placement = "below module"
    elif target < SP_BASE + len(sub_program()):
        placement = "inside module"
    else:
        placement = outside_module
    return (f"target_placement\t{placement}", f"target_recovered\t{recovered}", f"target_analysis\t{analysis}")


def writer_lines(target, writers):
    area = "vectors" if target < 0x100 else "call table" if target >= 0x5EE0 else "other"
    writer = "unavailable"
    if len(writers) == SP_BASE:
        word = target & ~1
        bits = writers[word] | writers[word + 1]
        labels = ("none", "Main CPU", "Sub CPU", "Main and Sub CPUs", "DMA",
                  "Main CPU and DMA", "Sub CPU and DMA", "Main and Sub CPUs and DMA")
        if bits < len(labels):
            writer = labels[bits]
    return f"target_sub_area\t{area}", f"target_writer\t{writer}"


TABLE_BOUNDARIES = frozenset((
    b"reset vector or stack unknown", b"unknown register or count", b"unknown PRG source",
    b"hardware or external input", b"startup instruction changed", b"transfer into startup table",
    b"startup proof budget", b"unsupported startup path", b"startup ended", b"unaligned device write",
    b"unmodeled device write", b"peripheral reset", b"PRG protection", b"Word RAM control", b"CDC",
    b"unmodeled gate write", b"CPU reset", b"interrupt",
))


TABLE_DEVICES = frozenset((
    b"PCM", b"reset and LEDs", b"memory control", b"CDC", b"timer", b"communication", b"interrupt mask",
    b"fader", b"CDD clock", b"CDD status", b"CDD command", b"font", b"graphics", b"other gate",
    b"multiple registers", b"unmapped", b"CDD clock: width", b"CDD clock: value not admitted",
    b"CDD clock: byte even", b"CDD clock: byte odd", b"CDD clock: long fader then clock",
    b"CDD clock: long clock then status",
))


FLAG_USES = (b"next reads flags", b"next replaces flags", b"flags unresolved")
TABLE_LOCKED_DEVICES = frozenset(b"reset and LEDs: TAS: " + use for use in FLAG_USES)
TABLE_READ_DEVICES = frozenset((
    b"reset and LEDs: long move to register", b"reset and LEDs: long move to memory", b"reset and LEDs: MOVEM",
    b"reset and LEDs: compare", b"reset and LEDs: logic",
    b"reset and LEDs: arithmetic",
    *(b"reset and LEDs: " + form + b": " + use
      for form in (b"bit set", b"bit clear", b"bit change", b"logic", b"arithmetic", b"masked read")
      for use in FLAG_USES),
    b"reset and LEDs: bit test zero", b"reset and LEDs: bit test LED", b"reset and LEDs: bit test version",
    b"reset and LEDs: bit test RES0", b"reset and LEDs: byte read", b"reset and LEDs: word read",
    b"reset and LEDs: stored read", b"reset and LEDs: masked read", b"reset and LEDs: other read",
    b"Word RAM", b"backup RAM", b"PCM", b"unmapped", b"reset and LEDs", b"memory control",
    b"CDC mode", b"CDC register", b"CDC host", b"CDC DMA", b"stopwatch", b"communication flags",
    b"Main command", b"Sub status", b"timer", b"interrupt mask", b"fader", b"CDD clock",
    b"CDD status", b"CDD command", b"font", b"graphics", b"subcode", b"other gate",
))


def table_lines(target, record):
    if target is None or not 0x5EE0 <= target < SP_BASE or target & 1:
        return ()
    version, _, rest = record.partition(b"\n")
    reason, _, lanes = rest.partition(b"\n")
    extra = ()
    if version == b"SCT2":
        device, _, lanes = lanes.partition(b"\n")
        if reason == b"hardware or external input":
            if device not in TABLE_READ_DEVICES:
                return ()
        elif reason == b"unsupported startup path":
            if device not in TABLE_LOCKED_DEVICES:
                return ()
        elif device == b"CDD clock: value unknown":
            if reason != b"unknown register or count":
                return ()
        elif device not in TABLE_DEVICES or reason != b"unmodeled device write":
            return ()
        extra = (f"table_device\t{device.decode('ascii')}",)
    elif version != b"SCT1":
        return ()
    if (reason not in TABLE_BOUNDARIES or len(lanes) != SP_BASE - 0x5EE0
            or any(bits > 7 for bits in lanes)):
        return ()
    i = target - 0x5EE0
    bits = lanes[i] | lanes[i + 1]
    writer = ("no writer found statically", "constant write observed", "value unknown",
              "constant and unknown writes")[bits & 3]
    if bits & 4:
        writer = "walk truncated"
    return (f"table_boundary\t{reason.decode('ascii')}", f"table_writer\t{writer}") + extra


def stop_lines(data, flags=None, writers=None, table=b""):
    lines = data.splitlines()
    if not lines or lines[0] != b"relift stop report 1" or b"end of report" not in lines:
        return ()
    fields = {}
    for line in lines[1:lines.index(b"end of report")]:
        key, separator, value = line.partition(b": ")
        if separator and key in STOP_FIELDS:
            if key in fields:
                return ()
            fields[key] = value
    kind = fields.get(b"kind", b"")
    cpu = fields.get(b"cpu id") if fields.get(b"guest layer") == b"segacd" and fields.get(b"cpu") == b"m68k" else None
    cpu_name = {b"0": "Main 68000", b"2": "Sub 68000"}.get(cpu, "unknown")
    target = address_of(fields.get(b"target", fields.get(b"at", b"")))
    site = address_of(fields.get(b"site", b""))
    result = (f"stop\t{kind.decode('ascii') if kind in STOP_KINDS else 'other'}", f"stop_cpu\t{cpu_name}",
              "target_region\t" + address_region(cpu, target), "site_region\t" + address_region(cpu, site))
    if flags is not None and cpu == b"2" and target is not None and target < PRG_SIZE:
        result += sub_prg_labels(target, flags)
    if writers is not None and cpu == b"2" and target is not None and target < SP_BASE:
        result += writer_lines(target, writers)
    if cpu == b"2" and kind == b"missed code" and (table_stop := TABLE_STOPS.get(fields.get(b"summary"))):
        result += (f"table_stop\t{table_stop}",)
        if table_stop == "unresolved":
            result += table_lines(target, table)
    return result


def read_stop(path, flags=None, writers=None, table=b""):
    try:
        with path.open("rb") as f:
            return stop_lines(f.read(256 * 1024), flags, writers, table)
    except OSError:
        return ()


def words(*items):
    return struct.pack(f">{len(items)}H", *(x & 0xFFFF for x in items))


def cartridge(acknowledge=False, select_case=False):
    rom = bytearray(CART_SIZE)
    rom[:8] = words(0xFF, 0xFF00, 0, 0x200)
    rom[0x100:0x110] = b"SEGA GENESIS    "
    rom[0x150:0x160] = b"RELIFT ABI PROBE"
    rom[0x1F0] = ord("U")
    main = [0x13FC, 2, 0xA1, 0x2001, 0x41F9, 0, CART_SIZE]
    for bank in range(4):
        main.extend([0x33FC, bank << 6, 0xA1, 0x2002, 0x43F9, 0x42, 0,
                     0x303C, 0xFFFF, 0x32D8, 0x51C8, 0xFFFC])
    if select_case:
        main.extend([0x13FC, 0x40, 0xA1, 0x0009, 0x13FC, 0x40, 0xA1, 0x0003,
                     0x1039, 0xA1, 0x0003, 0x4600, 0x0240, 0x000F, 0x33C0, 0xA1, 0x2012])
    main.extend([0x33FC, 0, 0xA1, 0x2002, 0x13FC, 1, 0xA1, 0x2001])
    copy = [x for i in range(8) for x in (0x33F9, 0xA1, 0x2020 + i * 2, 0xFF, REPORT_AT + i * 2)]
    if acknowledge:
        copy.extend([0x33F9, 0xFF, REPORT_AT, 0xA1, 0x2010])
    main.extend(copy + [0x6000 | ((-2 * (len(copy) + 1)) & 0xFF)])
    payload = words(*main)
    rom[0x200:0x200 + len(payload)] = payload
    return rom


def sub_program():
    guards = [0x6FFE, 0x7640, 0x76FE, 0x770C]
    code = [0x31FC, INIT, 0x802A]
    code += [x for i, addr in enumerate(guards) for x in (0x31FC, 0x3350 + i, addr)]
    code += [
        0x31FC, START, 0x8020,
        0x41F8, 0x7000, 0x43F8, 0x7700, 0x7000, 0x023C, 0x00FE, 0x4EB8, 0x5F16,
        0x40C2, 0x31C0, 0x8022, 0x31C1, 0x8024, 0x31C2, 0x8026,
    ]
    code += [x for i, addr in enumerate(guards) for x in (0x0C78, 0x3350 + i, addr, 0x6600, 0)]
    for n in range(4):
        branch_ext = len(code) - 1 - (3 - n) * 5
        code[branch_ext] = 2 * (len(code) + 3 - branch_ext)
    code += [0x31FC, 0x5AFE, 0x8028, 0x31FC, DONE, 0x802E, 0x4E75]
    body = words(*code)
    module = bytearray(0x100)
    module[:12] = b"MAIN    ABI\0"
    module[12:48] = words(
        0x100, 0, 0, 0, 0, len(module), 0, 0x20, 0, 0,
        0x10, 0x0A, 0x0A, 0x0A, 0, 0x4E75, 0x4E71, 0x4E71,
    )
    module[0x30:0x30 + len(body)] = body
    return module


def verdict(data):
    if len(data) < REPORT_AT + 16:
        return "not run"
    start, size, status, sr, guards, _, _, done = struct.unpack_from(">8H", data, REPORT_AT)
    if start != START:
        return "not run"
    if done != DONE:
        return "fail"
    return "pass" if (size, status, sr & 1, guards) == (2, 1, 1, 0x5AFE) else "fail"


def progress(data, released):
    if len(data) >= REPORT_AT + 16:
        if struct.unpack_from(">H", data, REPORT_AT)[0] == START:
            return "probe started"
        if struct.unpack_from(">H", data, REPORT_AT + 10)[0] == INIT:
            return "module init reached"
    return {0: "Sub not released", 1: "Sub released"}.get(released, "unavailable")


WAIT_LABELS = ("unclassified", "Main communication flag", "Sub communication flag", "both communication flags",
               "CDC", "CDD", "timer", "PRG-RAM", "other")


def read_poll(path):
    with path.open("rb") as f:
        tail = f.read(6)
    if not tail or len(tail) != {1: 3, 2: 3, 3: 5}.get(tail[0]):
        return None
    reasons = ("no repeated read", "address not absolute", "write seen in the loop", "branch not found")
    limit = len(WAIT_LABELS) + (len(reasons) if tail[0] >= 2 else 0)
    codes = tail[1:3]
    if any(label >= limit for label in codes):
        return None
    labels = tuple(WAIT_LABELS[label] if label < len(WAIT_LABELS) else "unclassified" for label in codes)
    if tail[0] == 1:
        return labels
    why = tuple(reasons[label - len(WAIT_LABELS)] if label >= len(WAIT_LABELS) else None for label in codes)
    access = ("none", "reads", "writes", "reads and writes")
    flags = ("no flag access", "flag reads", "flag writes", "flag reads and writes")
    activity = []
    for cpu, mask in enumerate(tail[3:]):
        if cpu == 1 and mask == 17:
            activity.append("reset range reads only; no flag access")
            continue
        if mask > 15 or (mask >> 2) & ~mask:
            return None
        activity.append(f"{access[mask & 3]}; {flags[mask >> 2]}")
    return (*labels, *why, *activity)


def run_result(data, returncode, stop, released=None, termination=None, waits=None):
    result = verdict(data)
    completed = (len(data) >= REPORT_AT + 16 and
                 struct.unpack_from(">H", data, REPORT_AT + 14)[0] == DONE and result != "not run")
    if not stop:
        if returncode:
            stop = ("stop\trun failed",)
        elif not completed:
            stop = ("stop\tnormal exit without completion", "progress\t" + progress(data, released))
            if termination is not None:
                run_end, sub_end = termination
                stop += (f"run_end\t{run_end}", f"sub_end\t{sub_end}")
                if run_end == "frame limit" and waits is not None:
                    main, sub, *reasons = waits
                    sub = sub if sub_end == "still running" else "unclassified"
                    stop += (f"main_wait\t{main}", f"sub_wait\t{sub}")
                    if reasons and reasons[0]:
                        stop += (f"main_wait_reason\t{reasons[0]}",)
                    if reasons and reasons[1] and sub_end == "still running":
                        stop += (f"sub_wait_reason\t{reasons[1]}",)
                    if len(reasons) == 4 and released and sub_end == "still running":
                        if reasons[0] == "no repeated read":
                            stop += (f"main_expansion_activity\t{reasons[2]}",)
                        if reasons[1] == "no repeated read":
                            stop += (f"sub_bus_activity\t{reasons[3]}",)
                else:
                    stop += ("sub_wait\tunclassified",)
    return ("fail" if returncode and result == "pass" else result), stop


def stage_inputs(root, bios, module, *, multiplex=False):
    project = root / "probe"
    project.mkdir()
    sub = sub_program() if module is None else module
    (project / "probe-sub.bin").write_bytes(sub)
    cart = cartridge() if module is None else cartridge(acknowledge=True, select_case=multiplex)
    (project / "probe-cart.bin").write_bytes(cart)
    (project / "relift.toml").write_text(
        '[game]\nguest = "segacd"\nname = "probe"\n'
        'mode1_cartridge = "probe-cart.bin"\nmode1_sub = "probe-sub.bin"\n'
        f'bios = {json.dumps(str(bios.resolve()))}\n', encoding="utf-8",
    )
    return project


def isolated_options(root, cwd, timeout):
    reports = root / "reports"
    reports.mkdir(mode=0o700)
    env = dict(os.environ, RELIFT_REPORT_DIR=str(reports), RELIFT_VIDEO="headless", RELIFT_SEGACD_MODE1_MAP="1",
               RELIFT_SEGACD_PRG_TRACE="1",
               XDG_CONFIG_HOME=str(root / "config"), XDG_DATA_HOME=str(root / "data"),
               XDG_STATE_HOME=str(root / "state"), XDG_CACHE_HOME=str(root / "runtime-cache"))
    return dict(cwd=cwd, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=timeout, env=env), reports


def build_probe(relift, root, opts):
    proc = subprocess.run([relift, "--cache-dir", str(root / "cache"), "-j", "4", "build"], **opts)
    return None if proc.returncode else root / "cache/projects/probe/build/host/probe"


def run_probe(exe, opts, frames=300):
    return subprocess.run([str(exe), "--headless", "--frames", str(frames), "--dump-ram", "ram.bin",
                           "--save", "disposable-save.bin"], **opts).returncode


def read_probe(exe, reports, project):
    flags = b""
    try:
        with (exe.parent / "mode1-target-map.bin").open("rb") as f:
            flags = f.read(PRG_SIZE + 1)
    except FileNotFoundError:
        pass
    maps = list(reports.glob("segacd-prg-writers-*"))
    writers = b""
    released = None
    termination = None
    if len(maps) == 1:
        with maps[0].open("rb") as f:
            writers = f.read(SP_BASE + 4)
        if len(writers) in (SP_BASE + 1, SP_BASE + 3) and writers[SP_BASE] in (0, 1):
            released = writers[SP_BASE]
            if len(writers) == SP_BASE + 3:
                run_ends = ("other", "frame limit", "guest stop")
                sub_ends = ("not entered", "still running", "STOP waiting for interrupt", "halted",
                            "returned", "other")
                run_end, sub_end = writers[SP_BASE + 1:]
                if run_end < len(run_ends) and sub_end < len(sub_ends):
                    termination = run_ends[run_end], sub_ends[sub_end]
            writers = writers[:SP_BASE]
    paths = list(reports.glob("relift-stop-*"))
    table = b""
    try:
        with (exe.parent / "mode1-table.bin").open("rb") as f:
            table = f.read(384)
    except FileNotFoundError:
        pass
    stop = read_stop(paths[0], flags, writers, table) if len(paths) == 1 else ()
    report = project / "ram.bin"
    tails = list(reports.glob("segacd-poll-tail-*"))
    waits = read_poll(tails[0]) if len(tails) == 1 else None
    return report.read_bytes() if report.is_file() else b"", stop, released, termination, waits, bool(paths) and not stop


def run(bios, relift, timeout):
    if bios is None or not bios.is_file() or not relift:
        return "not run", ()
    try:
        with tempfile.TemporaryDirectory(prefix="segacd-mode1-") as directory:
            root = Path(directory)
            project = stage_inputs(root, bios, None)
            opts, reports = isolated_options(root, project, timeout)
            exe = build_probe(relift, root, opts)
            if exe is None:
                return "not run", ("stop\tbuild failed",)
            code = run_probe(exe, opts)
            data, stop, released, termination, waits, _ = read_probe(exe, reports, project)
            return run_result(data, code, stop, released, termination, waits)
    except subprocess.TimeoutExpired:
        return "not run", ("stop\ttimeout",)
    except OSError:
        return "not run", ("stop\tI/O error",)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("bios", nargs="*", type=Path)
    parser.add_argument("--relift", default="relift")
    parser.add_argument("--timeout", type=int, default=580)
    parser.add_argument("--stop-report", type=Path)
    parser.add_argument("--limit", type=int)
    group = parser.add_mutually_exclusive_group()
    group.add_argument("--backup-ram", action="store_true")
    group.add_argument("--cd-bios", action="store_true")
    parser.add_argument("--case", action="append", default=[])
    args = parser.parse_args()
    if args.case and not args.cd_bios:
        parser.error("--case requires --cd-bios")
    if args.stop_report is not None:
        stop = read_stop(args.stop_report)
        print("\n".join(stop or ("stop\tno valid report",)))
        return 0 if stop else 2
    if args.timeout <= 0 or args.limit is not None and args.limit <= 0:
        return 2
    cli = shutil.which(args.relift)
    relift = str(Path(cli).resolve()) if cli else None
    images = args.bios[:args.limit] or [None]
    if args.cd_bios:
        from mode1_calls import run_group
        from mode1_cd_calls import CASES
        if any(name not in CASES for name in args.case):
            parser.error("unknown CD-BIOS call")
        return run_group([(name, build()) for name, build in CASES.items() if not args.case or name in args.case],
                         images, relift, args.timeout)
    if args.backup_ram:
        from mode1_calls import backup_ram
        return backup_ram(images, relift, args.timeout)
    counts = Counter()
    for image in images:
        result, stop = run(image, relift, args.timeout)
        counts[result] += 1
        print(f"{CASE}\t{result}")
        for line in stop:
            print(line)
    for result in ("pass", "fail", "not run"):
        print(f"{result}\t{counts[result]}")
    return 1 if counts["fail"] else 2 if counts["not run"] else 0


if __name__ == "__main__":
    raise SystemExit(main())
