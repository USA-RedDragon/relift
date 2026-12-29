import argparse
from pathlib import Path
import re
import subprocess
import sys

DLL = re.compile(r"[a-z0-9_.-]+\.dll", re.IGNORECASE | re.ASCII)
SYMBOL = re.compile(r"^\s+Symbol:\s*(.*?)\s*\(([0-9]+)\)$", re.ASCII)
WINDOWS = re.compile(r"# Windows [0-9]+\.[0-9]+\.[0-9]+\.[0-9]+")


def imports(binary, readobj):
    with binary.open("rb") as stream:
        if stream.read(2) != b"MZ":
            raise ValueError(f"{binary}: not a PE image")
    out = subprocess.run([readobj, "--coff-imports", str(binary.resolve())], check=True, capture_output=True, text=True)
    if out.stderr.strip():
        raise ValueError(f"{binary}: {out.stderr.strip()}")
    dll = None
    result = set()
    for line in out.stdout.splitlines():
        if line in ("Import {", "DelayImport {"):
            dll = None
        if line.startswith("  Name: "):
            dll = line.removeprefix("  Name: ").lower()
            if not DLL.fullmatch(dll):
                raise ValueError(f"{binary}: invalid imported DLL {dll!r}")
        if line.lstrip().startswith("Symbol:"):
            match = SYMBOL.fullmatch(line)
            if not dll or not match:
                raise ValueError(f"{binary}: unrecognized import {line!r}")
            name, ordinal = match.groups()
            result.add(f"{dll} {name or '#' + ordinal}")
    if not result:
        raise ValueError(f"{binary}: no imports found")
    return result


def confirmed(path):
    header, *pairs = path.read_text(encoding="ascii").splitlines()
    if not WINDOWS.fullmatch(header) or not pairs or pairs != sorted(set(pairs)):
        raise ValueError(f"{path}: expected Windows build header and sorted unique import pairs")
    for pair in pairs:
        dll, sep, name = pair.partition(" ")
        if not sep or dll != dll.lower() or not DLL.fullmatch(dll) or not name or any(c.isspace() for c in name):
            raise ValueError(f"{path}: invalid import pair {pair!r}")
    return set(pairs)


def main():
    parser = argparse.ArgumentParser(description="Check PE imports against native Windows export evidence.")
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--manifest", type=Path)
    mode.add_argument("--emit", action="store_true", help="list pairs for the native Windows probe")
    parser.add_argument("--readobj", default="llvm-readobj")
    parser.add_argument("binary", nargs="+", type=Path)
    args = parser.parse_args()
    try:
        known = confirmed(args.manifest) if args.manifest else set()
        all_pairs = set()
        missing = False
        for path in args.binary:
            pairs = imports(path, args.readobj)
            all_pairs.update(pairs)
            if args.manifest:
                for pair in sorted(pairs - known):
                    print(f"{path}: unconfirmed Windows import: {pair}", file=sys.stderr)
                    missing = True
        if args.emit:
            print(*sorted(all_pairs), sep="\n")
        return int(missing)
    except (OSError, ValueError, subprocess.CalledProcessError) as exc:
        print(f"windows-pe-imports: {exc}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
