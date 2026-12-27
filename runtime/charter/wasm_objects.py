"""Check scheduled quit ownership in the relocations of real WASI adapters."""

from collections import Counter
import os
from pathlib import Path
import re
import subprocess
from tempfile import TemporaryDirectory


ADAPTER_DIR = "host/wasm"
ADAPTERS = {"gba.c", "n64.c"}
OWNERS = {
    "rl_sched_break": "rl_wasm_scheduled_break",
    "rl_process_exit": "rl_wasm_scheduled_check",
}
NDS_ORDERED_EXIT = {("rl_process_exit", "on_frame"): 3, ("rl_process_exit", "power_off"): 1}
INCLUDES = {
    "genesis.c": ("guests/genesis", "guests/genesis/run", "guests/sms"),
    "gb.c": ("cpus/sm83", "cpus/sm83/include", "guests/gb", "guests/gb/exact", "guests/gb/exact/include"),
    "gba.c": ("cpus/arm32", "cpus/arm32/include", "guests/gba", "guests/gba/ppu",
              "guests/gba/run", "guests/gba/run/include"),
    "n64.c": ("cpus/mips", "cpus/mips/include", "cpus/rsp", "cpus/rsp/include",
              "guests/n64", "guests/n64/run", "guests/n64/run/include"),
    "nds.c": ("cpus/arm32", "cpus/arm32/include", "guests/nds", "guests/nds/run", "guests/nds/run/include"),
    "sms.c": ("cpus/z80", "cpus/z80/include", "guests/sms", "guests/sms/run", "guests/sms/run/include", "third_party/emu2149"),
    "linux.c": ("cpus/x64/include",),
}
FUNCTION = re.compile(r"([0-9a-f]+)\s+([lg])\s+F CODE\s+([0-9a-f]+)\s+(?:\.hidden\s+)?(\S+)")
SECTION = re.compile(r"RELOCATION RECORDS FOR \[([^]]+)\]:")
RELOCATION = re.compile(r"([0-9a-f]+)\s+(R_WASM_\w+)\s+(\S+)")


def check_relocations(name, report):
    if "file format wasm" not in report or "SYMBOL TABLE:" not in report:
        raise ValueError("expected a WebAssembly symbol table")
    functions, problems, calls = [], [], Counter()
    expected = {(api, owner): 1 for api, owner in OWNERS.items()} if name in ADAPTERS else {}
    if name == "nds.c":
        expected = NDS_ORDERED_EXIT
    section = None
    for raw in report.splitlines():
        line = raw.strip()
        if match := FUNCTION.fullmatch(line):
            start, binding, size, symbol = match.groups()
            start = int(start, 16)
            functions.append((start, start + int(size, 16), binding, symbol))
            if symbol in OWNERS:
                problems.append(f"{name}: unexpected definition of {symbol}")
        elif match := SECTION.fullmatch(line):
            section = match[1]
        elif section in {"CODE", "DATA"} and (match := RELOCATION.fullmatch(line)):
            offset, kind, value = match.groups()
            symbol = re.sub(r"[+-](?:0x[0-9a-fA-F]+|\d+)$", "", value)
            if symbol not in OWNERS:
                continue
            offset = int(offset, 16)
            enclosing = [(binding, function) for lo, hi, binding, function in functions if lo <= offset < hi]
            direct = section == "CODE" and kind == "R_WASM_FUNCTION_INDEX_LEB"
            if direct and len(enclosing) == 1 and enclosing[0][0] == "l":
                caller = (symbol, enclosing[0][1])
                if caller in expected:
                    calls[caller] += 1
                    continue
            owners = ", ".join(owner for api, owner in expected if api == symbol) or OWNERS[symbol]
            problems.append(f"{name}: {section} relocation to {symbol} belongs only in {owners}")
    for (symbol, owner), count in expected.items():
        if calls[symbol, owner] != count:
            problems.append(f"{name}: {owner} must directly call {symbol} {count} time(s)")
    return problems


def check_objects(root, read):
    root = Path(root)
    problems = []
    with TemporaryDirectory(prefix="wasm-charter-") as tmp:
        work = Path(tmp)
        env = dict(os.environ)
        env.setdefault("ZIG_LOCAL_CACHE_DIR", str(work / "zig-local"))
        env.setdefault("ZIG_GLOBAL_CACHE_DIR", str(work / "zig-global"))
        obj = work / "adapter.o"
        for path in sorted((root / ADAPTER_DIR).glob("*.c")):
            unit = path.relative_to(root).as_posix()
            source = work / path.name
            source.write_text(read(unit), encoding="utf-8")
            flags = [f"-I{inc}" for inc in ("core/include", "core", ".", ADAPTER_DIR, *INCLUDES.get(path.name, ()))]
            if path.name == "linux.c":
                (work / "image.bin").write_bytes(b"\0")
                flags += [f"--embed-dir={work}", "-DRL_IMAGE_BASE=65536", "-DRL_IMAGE_ENTRY=65536"]
            variants = (True,) if path.name in {"nds.c", "genesis.c"} else (False, True)
            for jspi in variants:
                mode = "jspi" if jspi else "wasi"
                defines = ["-DRL_WASM_JSPI"] if jspi else []
                try:
                    subprocess.run(["zig", "cc", "-target", "wasm32-wasi", "-mtail-call", "-std=gnu23",
                                    "-O0", "-femit-all-decls", *defines, *flags, "-c", source, "-o", obj],
                                   cwd=root, env=env, text=True, capture_output=True, check=True)
                    report = subprocess.run(["llvm-objdump", "--syms", "--reloc", obj],
                                            text=True, capture_output=True, check=True).stdout
                    problems.extend(f"{ADAPTER_DIR}/{problem} ({mode})" for problem in check_relocations(path.name, report))
                except subprocess.CalledProcessError as error:
                    problems.append(f"{unit}: {mode} ownership inspection failed: {error.stderr.strip()}")
                except (OSError, ValueError) as error:
                    return [f"{unit}: {mode} ownership inspection failed: {error}"]
    return problems
