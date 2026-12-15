#!/bin/sh
set -eu
src=$(cd "$(dirname "$0")" && pwd)
mkdir -p "$1"
cd "$1"
cc -shared -nostartfiles -O2 -fPIC -fno-builtin -fno-stack-protector -o scalar.so "$src/scalar.c" -lm -lc
"$RELIFT" import --as library --abi "$src/scalar.toml" scalar.so
"$RELIFT" build --crate-type static
lib=build/library/scalar
cc -Wall -Werror -fno-builtin -I"$lib" "$src/scalar_host.c" "$src/scalar.c" "$lib/libscalar.a" -lm -pthread -o direct
./direct
