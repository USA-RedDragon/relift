#!/usr/bin/env python3
"""Builds the on-console test PRX body (an SCE-less ET_DYN) with the relift SDK.

usage: build.py INCLUDE RUNTIME OUTDIR (headers, verified runtime kit, output)
Writes OUTDIR/console_test.elf. Building the module does not run hardware checks.
"""
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
SDK_SRC = HERE.parent.parent / "sdk"
TARGET = "--target=x86_64-pc-freebsd12-elf"


def run(*a):
    subprocess.run([str(x) for x in a], check=True)


def main():
    include, runtime, out = (Path(x).resolve() for x in sys.argv[1:])
    out.mkdir(parents=True, exist_ok=True)
    names = []
    for text in (SDK_SRC / "imports.txt", HERE / "imports-extra.txt"):
        for line in text.read_text().splitlines():
            f = line.split("#", 1)[0].split()
            if len(f) == 2 and f[1] not in names and not f[1].startswith("__") and not f[1].startswith("_"):
                names.append(f[1])
    (out / "names.h").write_text("static const char *const names[] = {\n" + "".join(f'    "{n}",\n' for n in names) + "};\n")
    cc = [TARGET, "-nostdinc", "-isystem", subprocess.check_output(["clang", "-print-resource-dir"], text=True).strip() + "/include",
          "-I", SDK_SRC / "include", "-isystem", include, "-include", SDK_SRC.parent / "orbis-signal.h", "-fPIC", "-march=btver2", "-fshort-wchar", "-O1", "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-I", out]
    run("clang", *cc, "-c", HERE / "console_test.c", "-o", out / "console_test.o")
    run("clang", TARGET, "-c", SDK_SRC / "crtlib.S", "-o", out / "crtlib.o")
    allimports = out / "imports-all.txt"
    allimports.write_text((SDK_SRC / "imports.txt").read_text() + (HERE / "imports-extra.txt").read_text())
    run("python3", "-I", SDK_SRC / "gen_stubs.py", allimports, out / "stubs")
    stubs = sorted((out / "stubs").glob("lib*.so"))
    run("ld.lld", "--no-undefined", "-shared", "-Bsymbolic", "--eh-frame-hdr", "--gc-sections", "-z", "max-page-size=0x4000", "-T", SDK_SRC / "link.ld",
        "--export-dynamic-symbol=relift_test_main", "-o", out / "console_test.elf", out / "console_test.o",
        out / "crtlib.o", *stubs, runtime / "libc.a", runtime / "libunwind.a", runtime / "libclang_rt.builtins.a")
    module = out / "console_test.elf"
    undefined = subprocess.check_output(["llvm-nm", "-Du", module], text=True).split()
    relocs = subprocess.check_output(["llvm-readelf", "-Wr", module], text=True)
    if "__tls_get_addr" not in undefined or "R_X86_64_DTPMOD64" not in relocs:
        raise SystemExit("module needs dynamic TLS through libkernel")
    print(out / "console_test.elf")


if __name__ == "__main__":
    main()
