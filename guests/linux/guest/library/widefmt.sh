#!/bin/sh
# Build the wide formatter twice: as written, and with the glibc fortify
# wrappers a distribution compiler (Ubuntu, Debian) turns on by default, which
# call __vswprintf_chk instead of vswprintf.
set -eu
src=$(cd "$(dirname "$0")" && pwd)
mkdir -p "$1"
cd "$1"
for variant in plain fortified; do
    mkdir -p "$variant"
    (
        cd "$variant"
        if [ "$variant" = plain ]; then
            flags="-U_FORTIFY_SOURCE"
            abi=widefmt.toml
        else
            flags="-D_FORTIFY_SOURCE=2"
            abi=widefmt_chk.toml
        fi
        cc -shared -nostartfiles -O2 -fPIC -fno-builtin -fno-stack-protector $flags -o widefmt.so "$src/widefmt.c" -lc
        "$RELIFT" import --as library --abi "$src/$abi" widefmt.so
        "$RELIFT" build --crate-type static
        lib=build/library/widefmt
        cc -Wall -Werror -I"$lib" "$src/widefmt_host.c" "$src/widefmt.c" "$lib/libwidefmt.a" -lm -pthread -o direct
        ./direct
    )
done
