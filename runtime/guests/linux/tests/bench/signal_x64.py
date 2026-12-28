#!/usr/bin/env python3
"""Check native and lifted syscall-only signal delivery; use build-slot.sh.

The x64 guest does not require the ARM64 runtime-code Rust static library.
All imported files, generated code and binaries stay in --build-dir.
"""
import argparse
from pathlib import Path
import subprocess


def check(binary, cwd):
    result = subprocess.run([str(binary)], cwd=cwd, text=True, capture_output=True, timeout=15)
    if result.stdout != "signal-ok\n" or result.returncode != 7:
        raise RuntimeError(f"known-answer mismatch: {binary}: {result}")
    print(f"{binary.name}: stdout='signal-ok\\n' exit=7")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--relift", required=True, type=Path)
    parser.add_argument("--build-dir", required=True, type=Path)
    args = parser.parse_args()
    build = args.build_dir.resolve()
    build.mkdir(parents=True, exist_ok=True)
    relift = args.relift.resolve()
    runtime = Path(__file__).resolve().parents[4]
    native = build / "signal-native"
    obj = build / "signal-native.o"
    subprocess.run(["clang", "-c", str(Path(__file__).with_suffix(".S")),
                    "-o", str(obj)], check=True)
    subprocess.run(["ld.lld", "-static", "-e", "_start", str(obj), "-o", str(native)], check=True)
    check(native, build)
    cache = build / "signal-cache"
    common = [str(relift), "--cache-dir", str(cache)]
    subprocess.run([*common, "import", str(native)], cwd=build, check=True)
    subprocess.run([*common, "--package.appimage", "never", "-j2", "--runtime-dir", str(runtime), "build"],
                   cwd=build, check=True)
    lifted = cache / "projects" / build.name / "build/host" / build.name
    check(lifted, build)


if __name__ == "__main__":
    main()
