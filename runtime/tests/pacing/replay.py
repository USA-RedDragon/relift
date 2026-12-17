#!/usr/bin/env python3
"""Linux-host fake-clock replay of the actual player callbacks (no ROM or SDL)."""

import argparse
import difflib
import os
from pathlib import Path
import shlex
import subprocess
import sys

HERE = Path(__file__).resolve().parent
RUNTIME = HERE.parent.parent
RUNNERS = {
    "gb": ("gb/exact/gbmain.c", "sm83", ("gb", "gb/exact/include")),
    "gba": ("gba/run/gbamain.c", "arm32", ("gba", "gba/run/include")),
    "n64": ("n64/run/n64main.c", "mips", ("n64", "n64/run/include")),
    "nds": ("nds/run/ndsmain.c", "arm32", ("nds", "nds/run/include")),
    "sms": ("sms/run/smsmain.c", "z80", ("sms", "sms/run/include")),
    "wiiu": ("wiiu/gx2.c", "ppc", ("wiiu",)),
}


def replay(name, scratch, source):
    relative, cpu, guest_includes = RUNNERS[name]
    production = RUNTIME / "guests" / relative
    includes = [RUNTIME / p for p in ("core", "core/include", "gpuapi/vk/gen",
                                      f"cpus/{cpu}", f"cpus/{cpu}/include")]
    if name == "n64":
        includes += [RUNTIME / "cpus/rsp", RUNTIME / "cpus/rsp/include"]
    includes += [production.parent, *(RUNTIME / "guests" / p for p in guest_includes)]
    exe = scratch / name
    env = {**os.environ, "TMPDIR": str(scratch), "TMP": str(scratch), "TEMP": str(scratch)}
    command = shlex.split(os.environ.get("CC", "clang"))
    command += ["-std=c11", "-O2", "-D_POSIX_C_SOURCE=200809L",
                "-Wall", "-Wextra", "-Werror", "-Wno-unused-parameter",
                "-ffunction-sections", "-fdata-sections", "-Wl,--gc-sections", "-pthread", "-lm",
                f"-DPROBE_{name.upper()}", f'-DPACING_SOURCE="{source or production}"']
    command += [f"-I{p}" for p in includes] + [str(HERE / "probe.c")]
    if name == "wiiu":
        command.append(str(production.with_name("surface.c")))
    command += ["-o", str(exe)]
    subprocess.run(command, env=env, check=True)
    trace = subprocess.run([str(exe)], env=env, check=True, stdout=subprocess.PIPE,
                           timeout=10, text=True).stdout
    return f"[{name}]\n" + trace


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("scratch", type=Path, help="private directory for compiler scratch and binaries")
    parser.add_argument("--runner", choices=RUNNERS, help="replay only this runner")
    parser.add_argument("--source", type=Path, help="use a substituted runner (negative controls)")
    parser.add_argument("--trace", action="store_true", help="print the trace rather than comparing it")
    args = parser.parse_args()
    if args.source and not args.runner:
        parser.error("--source requires --runner")
    scratch = args.scratch.resolve()
    scratch.mkdir(parents=True, exist_ok=True)
    actual = "".join(replay(n, scratch, args.source.resolve() if args.source else None)
                     for n in ([args.runner] if args.runner else RUNNERS))
    if args.trace:
        sys.stdout.write(actual)
        return 0
    expected = (HERE / "parent.trace").read_text()
    if args.runner:
        expected = f"[{args.runner}]" + expected.split(f"[{args.runner}]", 1)[1].split("[", 1)[0]
    if expected != actual:
        sys.stderr.writelines(difflib.unified_diff(expected.splitlines(keepends=True),
                                                   actual.splitlines(keepends=True),
                                                   fromfile="parent", tofile="actual"))
        return 1
    print(f"pacing: {len(actual.splitlines()) - (1 if args.runner else len(RUNNERS))} identical decisions")
    return 0


if __name__ == "__main__":
    sys.exit(main())
