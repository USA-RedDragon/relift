#!/bin/sh
# Run from the checkout with an absolute path to relift and an empty work directory.
set -eu
root=$(pwd)
relift=${1:?path to relift}
mkdir -p "${2:?working directory}"
cd "$2"
{
    printf '%s\n' '#include <stdio.h>' '#include <stdlib.h>' '#include <string.h>'
    sed -n '/^\/\/! ```c$/,/^\/\/! ```$/ { /^\/\/! ```/d; s|^//! ||p; }' "$root/guests/wasm/guest/tests/hello.rs"
} > hello.c
zig cc -target wasm32-wasi -O2 hello.c -o input.wasm
printf 'hello, relift wasm (3 args)\nfib(20) = 6765\nH10 = 2.928968253968\nmalloc ok 1\n' > expected
check() {
    rc=0
    wasmtime "$1" a b > actual || rc=$?
    test "$rc" = 3
    diff -u expected actual
}
check input.wasm
"$relift" build --target wasm32-wasip1
test -s build/wasm32-wasip1/module.c
if cmp -s input.wasm command.wasm; then
    printf '%s\n' 'expected a recompiled command, got the original module' >&2
    exit 1
fi
check command.wasm
