#!/bin/sh
set -eu
src=$(cd "$(dirname "$0")" && pwd)
mkdir -p "$1"
cd "$1"
cc -shared -nostartfiles -O2 -fPIC -fno-builtin -fno-stack-protector -o widefmt.so "$src/widefmt.c" -lc
"$RELIFT" import --as library --abi "$src/widefmt.toml" widefmt.so
"$RELIFT" build --crate-type static
lib=build/library/widefmt
cc -Wall -Werror -I"$lib" "$src/widefmt_host.c" "$src/widefmt.c" "$lib/libwidefmt.a" -lm -pthread -o direct
./direct
