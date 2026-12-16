#!/bin/sh
# Run from the checkout with an absolute path to relift and a scratch directory.
set -eu
corpus=$PWD/guests/linux/guest/corpus/x86_64_syscall
relift=${1:?path to relift}
mkdir -p "${2:?working directory}"
cd "$2"
zig cc -target x86_64-linux-musl -fno-stack-protector -O2 -c "$corpus/freestanding.c" -o program.o
zig cc -target x86_64-linux-musl -nostdlib -static program.o -o program
"$relift" import --cache-dir "$PWD/cache" ./program
"$relift" build --target wasm32-wasip1
wasmtime command.wasm > actual
sed -n '/^raw write$/p' "$corpus/expected.x86_64.stdout" > expected
test -s expected
diff -u expected actual
