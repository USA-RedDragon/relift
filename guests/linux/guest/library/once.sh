#!/bin/sh
set -eu
src=$(cd "$(dirname "$0")" && pwd)
mkdir -p "$1"
cd "$1"
cc -shared -nostartfiles -O2 -fPIC -fno-builtin -o once.so "$src/once.c" -lc
"$RELIFT" import --as library --abi "$src/once.toml" once.so
"$RELIFT" build --crate-type static
cd build/library/once
cc -Wall -Werror -I. "$src/once_host.c" libonce.a -lm -pthread -o direct
./direct