"""Generate and compare authored Sega CD ABI disc probes, without firmware code."""

import argparse
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile


HERE = Path(__file__).resolve().parent
REPORT_AT = 0x1000
REPORT = struct.Struct(">H4I3H")
DONE = 0xA55A
CASES = ("cdbios",)
DEFAULT_TIMEOUT_SECONDS = 600
STOP_EXIT_STATUS = 70
STOP_KINDS = ("missed code", "no instruction", "bad resume")


def words(*items):
    return struct.pack(f">{len(items)}H", *(value & 0xFFFF for value in items))


def layout(group):
    return json.loads((HERE / f"{group}.json").read_text())


def main_receiver(count):
    """Return authored 68000 code that copies the mailbox-announced Sub report."""
    return words(
        0x0C79, 0x600D, 0x00A1, 0x2022, 0x66F6,
        0x13FC, 3, 0x00A1, 0x2001,
        0x41F9, 2, 0x7000, 0x43F9, 0x00FF, REPORT_AT,
        0x303C, count * REPORT.size // 2 - 1, 0x32D8, 0x51C8, 0xFFFC, 0x60FE,
    )


def generate(spec, root):
    """Build the group disc and a matching receiver for the authored boot ROM."""
    assert len(spec["cases"]) > 0
    root.mkdir(parents=True, exist_ok=True)
    loop = [
        0x36DC, 0x301C, 0x221C, 0x205C, 0x225C, 0x244F, 0x361C, 0x44C3,
        0x4EB8, spec["entry"], 0x40C3,
        0x26C0, 0x26C1, 0x26C8, 0x26C9, 0x36C3,
        0x7800, 0xB5CF, 0x57C4, 0x36C4, 0x2E4A, 0x36FC, DONE,
    ]
    start = words(
        0x31FC, 0x0300, 0x8004,
        0x47F8, 0x7000, 0x49F8, 0x6200, 0x343C, len(spec["cases"]) - 1,
    )
    end = words(0x51CA, -(len(loop) * 2 + 2), 0x31FC, 0x600D, 0x8022, 0x4E75)
    sub = start + words(*loop) + end
    table = b"".join(
        struct.pack(">HHIIIH", idx, row["selector"], *row["input"], 1 - row["expected"].get("carry", 0))
        for idx, row in enumerate(spec["cases"], 1)
    )
    assert len(sub) <= 0x1D0 and len(table) <= 0x600
    image = bytearray(32 * 2048)
    image[:16] = b"SEGADISCSYSTEM  "
    image[0x10:0x1B] = b"RELIFT PROB"
    image[0x1F0] = ord("U")
    image[0x30:0x50] = struct.pack(">8I", 0x200, 0x600, 0, 0, 0x800, 0x800, 0, 0)
    receiver = main_receiver(len(spec["cases"]))
    image[0x200:0x200 + len(receiver)] = receiver
    image[0x800:0x80C] = b"MAIN    SUB\0"
    image[0x80C:0x830] = words(
        0x100, 0, 0, 0, 0, 0x800, 0, 0x20, 0, 0, 0x0E, 0x10, 0x0C, 0x0C, 0, 0x4E75, 0x4E75, 0x4E75,
    )
    image[0x830:0x830 + len(sub)] = sub
    image[0xA00:0xA00 + len(table)] = table
    (root / "data.bin").write_bytes(image)
    (root / "audio.bin").write_bytes(bytes(32 * 2352))
    (root / "receiver.bin").write_bytes(receiver)
    (root / "probe.cue").write_text(
        'FILE "data.bin" BINARY\n TRACK 01 MODE1/2048\n INDEX 01 00:00:00\n'
        'FILE "audio.bin" BINARY\n TRACK 02 AUDIO\n INDEX 01 00:00:00\n'
    )


def probe_record(ram, idx):
    at = REPORT_AT + (idx - 1) * REPORT.size
    if len(ram) >= at + REPORT.size:
        ident, *values, marker = REPORT.unpack_from(ram, at)
        if marker == DONE and ident == idx:
            return values
    return None


def compare(spec, ram, synthetic=False):
    """Return one verdict per entry; no raw result records leave the run."""
    results = {}
    for idx, row in enumerate(spec["cases"], 1):
        status = "unresolved"
        if (record := probe_record(ram, idx)) is not None:
            d0, d1, a0, a1, sr, stack = record
            observed = dict(d0=d0, d1=d1, a0=a0, a1=a1)
            expected = row["expected"]
            ok = stack == 0xFF
            for name, value in expected.items():
                if name == "carry":
                    ok &= (sr & 1) == value
                elif name == "a0_range":
                    ok &= value[0] <= a0 <= value[1] and a0 % 2 == 0
                else:
                    mask, wanted = value
                    ok &= (observed[name] & mask) == wanted
            status = "pass" if ok else "fail"
            if status == "pass" and not synthetic and row["strictness"] not in {
                "carry", "masked registers",
            }:
                status = "unresolved"
        ident = row["id"]
        order = {"pass": 0, "unresolved": 1, "fail": 2}
        if ident not in results or order[status] > order[results[ident]]:
            results[ident] = status
    return results


def print_report(entries):
    for entry, status in entries.items():
        print(f"{entry}\t{status}")
    return 1 if "fail" in entries.values() else 2 if "unresolved" in entries.values() else 0


def run_failure_detail(status, report_dir):
    detail = f"run failed (exit status {status}"
    if status == STOP_EXIT_STATUS:
        try:
            reports = list(report_dir.glob("relift-stop-*.txt"))
            if len(reports) == 1 and not reports[0].is_symlink() and reports[0].is_file():
                with reports[0].open("rb") as report:
                    if report.readline(32) == b"relift stop report 1\n":
                        line = report.readline(64)
                        if (line == b"kind: genesis\n"
                                and report.readline(64) == b"summary: unlifted Z80 upload at reset\n"
                                and b"\nend of report\n" in b"\n" + report.read(96 * 1024)):
                            detail += "; stop kind: genesis; summary: unlifted Z80 upload at reset"
                        for kind in STOP_KINDS:
                            if line == f"kind: {kind}\n".encode("ascii"):
                                detail += f"; stop kind: {kind}"
                                break
        except OSError:
            pass
    return detail + ")"


def run_local(bios, output, relift, timeout_seconds=DEFAULT_TIMEOUT_SECONDS):
    """Run authorized local firmware only; no source, build, or RAM dump is exported."""
    inventory = HERE.parents[1] / "docs/coverage/segacd/bios.tsv"
    results = {
        line.partition("\t")[0]: "unresolved"
        for line in inventory.read_text().splitlines()
        if line and not line.startswith("#") and not line.startswith("id\t")
    }
    for group in CASES:
        spec = layout(group)
        ram = b""
        stage = "import"
        try:
            output.mkdir(parents=True, exist_ok=True)
            with tempfile.TemporaryDirectory(dir=output) as directory:
                root = Path(directory).resolve()
                project = root / "probe"
                project.mkdir()
                generate(spec, root)
                base = [relift, "--cache-dir", str(root / "cache")]
                opts = dict(cwd=project, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                            check=True, timeout=timeout_seconds,
                            env={**os.environ, "RELIFT_REPORT_DIR": str(root)})
                subprocess.run(base + ["import", "--guest", "segacd", str(root / "probe.cue")], **opts)
                manifest = project / "relift.toml"
                with manifest.open("a") as handle:
                    handle.write("\nbios = " + json.dumps(str(bios.resolve())) + "\n")
                stage = "build"
                subprocess.run(base + ["-j", "4", "build"], **(opts | {"stderr": subprocess.PIPE}))
                exe = root / "cache/projects/probe/build/host/probe"
                stage = "run"
                report_dir = root / "run-reports"
                report_dir.mkdir(mode=0o700)
                run_opts = opts | {"env": opts["env"] | {"RELIFT_REPORT_DIR": str(report_dir)}}
                try:
                    subprocess.run([str(exe), "--headless", "--frames", "600", "--dump-ram", "ram.bin",
                                    "--save", "disposable-save.bin"], **run_opts)
                except subprocess.CalledProcessError as error:
                    print(f"{group}: {run_failure_detail(error.returncode, report_dir)}", file=sys.stderr)
                else:
                    stage = "report"
                    ram = (project / "ram.bin").read_bytes()
        except subprocess.TimeoutExpired:
            print(f"{group}: {stage} timed out", file=sys.stderr)
        except (OSError, subprocess.SubprocessError) as error:
            detail = "no report" if stage == "report" else f"{stage} failed"
            if stage == "build" and isinstance(error, subprocess.CalledProcessError) and error.stderr:
                lines = error.stderr.decode(errors="replace").strip().splitlines()
                if lines:
                    detail += f": {lines[-1]}"
            print(f"{group}: {detail}", file=sys.stderr)
        else:
            if stage == "report" and not any(probe_record(ram, i) for i in range(1, len(spec["cases"]) + 1)):
                print(f"{group}: no report", file=sys.stderr)
        results.update(compare(spec, ram))
    try:
        with (output / "results.tsv").open("x") as handle:
            handle.writelines(f"{entry}\t{status}\n" for entry, status in results.items())
    except OSError:
        print("results: no report", file=sys.stderr)
        return print_report(dict.fromkeys(results, "unresolved"))
    return print_report(results)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    for name in ("generate", "compare-authored"):
        command = commands.add_parser(name)
        command.add_argument("group", choices=CASES)
        command.add_argument("path", type=Path)
    run = commands.add_parser("run")
    run.add_argument("bios", type=Path)
    run.add_argument("output", type=Path)
    run.add_argument("--relift", default="relift")
    run.add_argument("--timeout-seconds", type=int, default=DEFAULT_TIMEOUT_SECONDS,
                     help="limit per import, build, and run step (default: %(default)s)")
    args = parser.parse_args()
    if args.command == "generate":
        generate(layout(args.group), args.path)
        return 0
    if args.command == "compare-authored":
        return print_report(compare(layout(args.group), args.path.read_bytes(), synthetic=True))
    if args.timeout_seconds <= 0:
        parser.error("--timeout-seconds must be positive")
    relift = shutil.which(args.relift)
    command = str(Path(relift).resolve()) if relift else args.relift
    return run_local(args.bios, args.output, command, args.timeout_seconds)


if __name__ == "__main__":
    raise SystemExit(main())
