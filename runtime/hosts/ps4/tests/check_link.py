"""Compare the actual source-runtime link with the pinned SDK control."""
import argparse
from pathlib import Path
import re
import shlex
import subprocess


RUNTIME = {"crt1.o", "libc.a", "libunwind.a", "libclang_rt.builtins.a"}
IMPORTS = ["libkernel.so", "libSceGnmDriver.so", "libSceVideoOut.so", "libScePad.so", "libSceUserService.so"]


def need(condition, message):
    if not condition:
        raise SystemExit(message)


def read_dependencies(elf):
    dependencies = elf.with_suffix(".d").read_text().replace("\\\n", " ").splitlines()[0]
    return [Path(path).resolve() for path in shlex.split(dependencies.split(":", 1)[1])]


def check_inputs(candidate, runtime, reference):
    inputs = read_dependencies(candidate)
    actual = [p for p in inputs if p.name in RUNTIME]
    expected = [runtime / name for name in ("crt1.o", "libunwind.a", "libc.a", "libclang_rt.builtins.a")]
    need(actual == expected, f"link did not use exactly the source-built runtime inputs: {actual}")
    if reference:
        control = read_dependencies(reference)
        pthread = [p for p in control if p.name == "libpthread.a"]
        need(all(p.read_bytes() == b"!<arch>\n" for p in pthread), "SDK's pthread archive is not empty")
        control = [p for p in control if p not in pthread]
        need(
            [p for p in inputs if p.name not in RUNTIME] == [p for p in control if p.name not in RUNTIME],
            "non-runtime link input inventory differs",
        )
        need(
            [p.name for p in inputs if p.name != "libclang_rt.builtins.a"] == [p.name for p in control],
            "link input order differs",
        )
    print(f"verified link input inventory ({len(inputs)} files)")


def check_relift_sdk(candidate, runtime):
    build = candidate.parent.resolve()
    sdk = Path(__file__).resolve().parent.parent / "sdk"
    inputs = read_dependencies(candidate)
    sdk_inputs = [p for p in inputs if p.name in RUNTIME or p.suffix in (".ld", ".x", ".so")]
    expected = [sdk / "link.ld", build / "crt1.o"]
    expected += [runtime / name for name in ("libunwind.a", "libc.a", "libclang_rt.builtins.a")]
    expected += [build / "stubs" / name for name in IMPORTS]
    need(sdk_inputs == expected, f"unexpected SDK link inputs: {sdk_inputs}")
    imports = needed(candidate)
    need(imports == IMPORTS, f"unexpected DT_NEEDED: {imports}")
    undefined = {s[-1] for s in symbol_inventory(candidate, "--dyn-syms") if s[3]}
    defined = {s[-1] for s in symbol_inventory(candidate, "--syms") if not s[3]}
    need("_start" in defined and "_sceProcessParam" in defined, "missing relift startup symbols")
    need({"scePadInit", "sceGnmSubmitDone", "sceVideoOutOpen", "sceUserServiceInitialize"} <= undefined,
         "platform calls are not dynamic imports")
    print(f"verified relift startup, linker script and {len(imports)} import stubs")


def archive_members(path):
    return subprocess.check_output(["llvm-ar", "t", path], text=True).splitlines()


def check_archive_rosters(runtime, reference):
    old_libc = archive_members(reference / "libc.a")
    new_libc = archive_members(runtime / "libc.a")
    builtins = archive_members(runtime / "libclang_rt.builtins.a")
    need(new_libc + builtins == old_libc, "ordered libc/builtins archive roster differs from the SDK")
    unwind = archive_members(runtime / "libunwind.a")
    need(unwind == archive_members(reference / "libunwind.a"), "ordered unwinder archive roster differs from the SDK")
    print(f"verified ordered archive rosters: {len(new_libc)} libc, {len(builtins)} builtins, {len(unwind)} unwind")


def readelf(elf, *options):
    return subprocess.check_output(["readelf", "--wide", *options, elf], text=True)


def symbol_inventory(elf, *options):
    result = []
    for line in readelf(elf, *options).splitlines():
        fields = line.split()
        if len(fields) >= 8 and re.fullmatch(r"\d+:", fields[0]):
            _, _, _, kind, binding, visibility, section, name, *_ = fields
            result.append((kind, binding, visibility, section == "UND", name))
    return result


def needed(elf):
    return re.findall(r"\(NEEDED\).*\[([^\]]+)\]", readelf(elf, "-d"))


def retained(elf):
    parts = re.findall(r"/([^/\s]+\.a)\(([^()]+)\):", elf.with_suffix(".map").read_text())
    return {(lib if lib != "libclang_rt.builtins.a" else "libc.a", obj) for lib, obj in parts}


def compare(candidate, reference):
    for field in ("Class", "Data", "OS/ABI", "ABI Version", "Type", "Machine", "Flags"):
        pattern = rf"^\s*{re.escape(field)}:\s*(.*)$"
        a, b = (re.search(pattern, readelf(p, "-h"), re.M) for p in (candidate, reference))
        need(a and b and a[1] == b[1], f"ELF {field} differs")
    imports = needed(candidate)
    need(imports and imports == needed(reference), f"DT_NEEDED differs: {imports}")
    need(all(Path(i).name == i for i in imports), f"path-bearing imports: {imports}")
    segments = re.compile(r"^\s*(\w+)\s+(?:0x[0-9a-f]+\s+){5}([RWE ]*?)\s+(0x[0-9a-f]+)\s*$", re.M)
    a, b = (segments.findall(readelf(p, "-l")) for p in (candidate, reference))
    need(a and a == b, "ELF program header types, permissions or alignment differ")
    for options in (("--dyn-syms",), ("--syms",)):
        a, b = (sorted(s for s in symbol_inventory(p, *options) if s[1] != "LOCAL") for p in (candidate, reference))
        need(a == b, f"{options[0]} external symbol inventory differs: added {sorted(set(a)-set(b))}, removed {sorted(set(b)-set(a))}")
        print(f"verified {len(a)} external {options[0]} entries (including binding, visibility and imports)")
    a, b = (retained(p) for p in (candidate, reference))
    need(a and a == b, f"retained archive members differ: added {sorted(a-b)}, removed {sorted(b-a)}")
    print(f"verified {len(a)} retained archive members, DT_NEEDED: {', '.join(imports)}")
    a, b = ({s for s in symbol_inventory(p, "--syms") if s[1] == "LOCAL"} for p in (candidate, reference))
    print(f"local symbol differences: {len(a-b)} added, {len(b-a)} removed")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("candidate", type=Path)
    parser.add_argument("runtime", type=lambda path: Path(path).resolve())
    parser.add_argument("--reference", type=Path)
    parser.add_argument("--relift-sdk", action="store_true")
    args = parser.parse_args()
    if args.relift_sdk:
        check_relift_sdk(args.candidate, args.runtime)
        return
    check_inputs(args.candidate, args.runtime, args.reference)
    if args.reference:
        reference_inputs = read_dependencies(args.reference)
        sdk_lib = next(path.parent for path in reference_inputs if path.name == "crt1.o")
        check_archive_rosters(args.runtime, sdk_lib)
        compare(args.candidate, args.reference)


if __name__ == "__main__":
    main()
