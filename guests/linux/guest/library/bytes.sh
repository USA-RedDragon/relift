#!/bin/sh
set -eu
src=$(cd "$(dirname "$0")" && pwd)
mkdir -p "$1"
cd "$1"
cc -shared -nostartfiles -O2 -fPIC -fno-builtin -fno-stack-protector -o bytes.so "$src/bytes.c" -lc
"$RELIFT" import --as library --abi "$src/bytes.toml" bytes.so
"$RELIFT" build --crate-type static
cd build/library/bytes
cc -Wall -Werror -I. "$src/bytes_host.c" libbytes.a -lm -pthread -o direct
./direct