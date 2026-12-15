#!/bin/sh
set -eu
src=$(cd "$(dirname "$0")" && pwd)
mkdir -p "$1"
cd "$1"
cc -shared -nostartfiles -O2 -fPIC -fno-builtin -fno-stack-protector -o loc.so "$src/locale.c" -lc
"$RELIFT" import --as library --abi "$src/locale.toml" loc.so
"$RELIFT" build --crate-type static
cd build/library/loc
cc -Wall -Werror -I. "$src/locale_host.c" libloc.a -lm -pthread -o direct
./direct