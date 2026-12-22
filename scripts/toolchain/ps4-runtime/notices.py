#!/usr/bin/env python3
"""Emit the PS4 C-runtime sidecar from the same verified trees as the linker."""
import hashlib
from pathlib import Path
import sys

root = Path(sys.argv[1])
musl, unwind = sys.argv[2:4]
output = Path(sys.argv[4])
parts = [b"relift PS4 C runtime and startup notices\n"]


def include(title, path, digest):
    data = (root / path).read_bytes()
    if hashlib.sha256(data).hexdigest() != digest:
        raise SystemExit(f"unexpected notice bytes in {path}")
    parts.extend([f"\n--- {title} | {path} ---\n".encode(), data, b"\n"])


include(f"OpenOrbis/musl {musl} (musl 1.2.0, libc.a and crt1.o)", "musl/COPYRIGHT",
        "afe1df384787fce3577f3356b8b0d417381483f7c704eacb63f8050349fac77a")
for name in ("setjmp", "longjmp"):
    path = f"src/setjmp/ps4/{name}.s"
    header = (root / "musl" / path).read_bytes().splitlines()[0]
    if not (header.startswith(b"/* Copyright") and b"MIT license" in header):
        raise SystemExit(f"review changed assembly notice in {path}")
    parts.extend([f"\n{path}\n".encode(), header, b"\n"])
include(f"OpenOrbis/llvm-project {unwind} (libunwind.a)", "libunwind/LICENSE.TXT",
        "b5efebcaca80879234098e52d1725e6d9eb8fb96a19fce625d39184b705f7b6d")
include("LLVM compiler-rt 22.1.8 (libclang_rt.builtins.a)", "crt/LICENSE.TXT",
        "1a8f1058753f1ba890de984e48f0242a3a5c29a6a8f2ed9fd813f36985387e8d")
output.write_bytes(b"".join(parts))
