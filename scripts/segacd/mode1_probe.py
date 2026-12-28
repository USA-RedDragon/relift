"""Run the authored Mode 1 BRMINIT probe with local firmware only."""

import argparse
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
DONE = 0xA55A
CART_SIZE = 0x1000
REPORT_AT = 0x1000
STOP_KINDS = {b"missed code", b"no instruction", b"bad resume"}
STOP_FIELDS = {b"kind", b"guest layer", b"cpu", b"cpu id", b"target", b"at", b"site"}


def address_region(cpu, field):
    match = re.fullmatch(rb"0x([0-9a-fA-F]{1,16})(?:[ \t].*)?", field)
    if not match or cpu not in (b"0", b"2"):
        return "unknown"
    address = int(match[1], 16)
    if cpu == b"2":
        if address < 0x080000:
            return "PRG-RAM"
        return "word RAM" if address < 0x0E0000 else "unmapped"
    if 0xE00000 <= address < 0x1000000:
        return "work RAM"
    if address < CART_SIZE + 0x6000 + len(sub_program()):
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


def stop_lines(data):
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
    return (f"stop\t{kind.decode('ascii') if kind in STOP_KINDS else 'other'}", f"stop_cpu\t{cpu_name}",
            "target_region\t" + address_region(cpu, fields.get(b"target", fields.get(b"at", b""))),
            "site_region\t" + address_region(cpu, fields.get(b"site", b"")))


def read_stop(path):
    try:
        with path.open("rb") as f:
            return stop_lines(f.read(256 * 1024))
    except OSError:
        return ()


def words(*items):
    return struct.pack(f">{len(items)}H", *(x & 0xFFFF for x in items))


def cartridge(sub_length):
    rom = bytearray(CART_SIZE)
    rom[:8] = words(0xFF, 0xFF00, 0, 0x200)
    rom[0x100:0x110] = b"SEGA GENESIS    "
    rom[0x150:0x160] = b"RELIFT ABI PROBE"
    rom[0x1F0] = ord("U")
    main = [
        0x13FC, 2, 0xA1, 0x2001,
        0x41F9, 0, CART_SIZE, 0x43F9, 0x42, 0,
        0x303C, (0x6000 + sub_length) // 2 - 1, 0x32D8, 0x51C8, 0xFFFC,
        0x13FC, 1, 0xA1, 0x2001,
    ]
    copy = [x for i in range(8) for x in (0x33F9, 0xA1, 0x2020 + i * 2, 0xFF, REPORT_AT + i * 2)]
    main.extend(copy + [0x6000 | ((-2 * (len(copy) + 1)) & 0xFF)])
    payload = words(*main)
    rom[0x200:0x200 + len(payload)] = payload
    return rom


def sub_program():
    guards = [0x6FFE, 0x7640, 0x76FE, 0x770C]
    code = [x for i, addr in enumerate(guards) for x in (0x31FC, 0x3350 + i, addr)]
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


def run(bios, relift, timeout):
    if bios is None or not bios.is_file() or not relift:
        return "not run", ()
    with tempfile.TemporaryDirectory(prefix="segacd-mode1-") as directory:
        root = Path(directory)
        project = root / "probe"
        project.mkdir()
        sub = sub_program()
        (project / "probe-sub.bin").write_bytes(sub)
        (project / "probe-cart.bin").write_bytes(cartridge(len(sub)))
        (project / "relift.toml").write_text(
            '[game]\nguest = "segacd"\nname = "probe"\n'
            'mode1_cartridge = "probe-cart.bin"\nmode1_sub = "probe-sub.bin"\n'
            f'bios = {json.dumps(str(bios.resolve()))}\n', encoding="utf-8",
        )
        reports = root / "reports"
        reports.mkdir(mode=0o700)
        env = dict(os.environ, RELIFT_REPORT_DIR=str(reports), RELIFT_VIDEO="headless",
                   XDG_CONFIG_HOME=str(root / "config"), XDG_DATA_HOME=str(root / "data"),
                   XDG_STATE_HOME=str(root / "state"), XDG_CACHE_HOME=str(root / "runtime-cache"))
        opts = dict(cwd=project, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=timeout, env=env)
        try:
            proc = subprocess.run([relift, "--cache-dir", str(root / "cache"), "-j", "4", "build"], **opts)
            if proc.returncode:
                return "not run", ("stop\tbuild failed",)
            exe = root / "cache/projects/probe/build/host/probe"
            proc = subprocess.run([str(exe), "--headless", "--frames", "300", "--dump-ram", "ram.bin",
                                   "--save", "disposable-save.bin"], **opts)
            stops = [lines for path in sorted(reports.glob("relift-stop-*")) if (lines := read_stop(path))]
            stop = stops[0] if len(stops) == 1 else ("stop\trun failed",) if proc.returncode else ()
            report = project / "ram.bin"
            if not report.is_file():
                return "not run", stop
            result = verdict(report.read_bytes())
            return ("fail" if proc.returncode and result == "pass" else result), stop
        except subprocess.TimeoutExpired:
            return "not run", ("stop\ttimeout",)
        except OSError:
            return "not run", ("stop\tI/O error",)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("bios", nargs="?", type=Path)
    parser.add_argument("--relift", default="relift")
    parser.add_argument("--timeout", type=int, default=580)
    parser.add_argument("--stop-report", type=Path)
    args = parser.parse_args()
    if args.stop_report is not None:
        stop = read_stop(args.stop_report)
        print("\n".join(stop or ("stop\tno valid report",)))
        return 0 if stop else 2
    if args.timeout <= 0:
        return 2
    cli = shutil.which(args.relift)
    result, stop = run(args.bios, str(Path(cli).resolve()) if cli else None, args.timeout)
    print(f"{CASE}\t{result}")
    for line in stop:
        print(line)
    print(f"pass\t{int(result == 'pass')}\nfail\t{int(result == 'fail')}\nnot run\t{int(result == 'not run')}")
    return {"pass": 0, "fail": 1, "not run": 2}[result]


if __name__ == "__main__":
    raise SystemExit(main())
