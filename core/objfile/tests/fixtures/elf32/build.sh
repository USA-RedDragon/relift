#!/bin/sh
# Rebuilds the i386 fixtures with zig 0.17.1 and llvm-objcopy. Run in this directory.
set -e
zig cc -target x86-linux-musl -static -nostdlib -Os -g0 -o tiny32 tiny.c
zig cc -target x86-linux-gnu.2.17 -shared -fPIC -Os -g0 \
    -Wl,-rpath,/opt/x:/opt/y -Wl,--enable-new-dtags -o dso32.so dso.c
zig cc -target x86-linux-gnu.2.28 -g0 -o dyn32 t.c
# -g0 applies to t.c, not Zig's cached glibc startup objects. Strip their
# DWARF without dropping the symbol and relocation tables for the tests.
llvm-objcopy --remove-section='.debug_*' dyn32
