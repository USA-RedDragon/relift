#!/bin/sh
# Build the byte and string routines twice: as written, and with the glibc
# fortify wrappers a distribution compiler (Ubuntu, Debian) turns on by
# default. Fortified, calls on sizes the compiler can see are inlined away and
# the rest become __memcpy_chk, __strcpy_chk and friends.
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
            abi=bytes.toml
            host=
        else
            flags="-D_FORTIFY_SOURCE=2 -DCHECKED"
            abi=bytes_chk.toml
            host=-DCHECKED
        fi
        cc -shared -nostartfiles -O2 -fPIC -fno-builtin -fno-stack-protector $flags -o bytes.so "$src/bytes.c" -lc
        "$RELIFT" import --as library --abi "$src/$abi" bytes.so
        "$RELIFT" build --crate-type static
        cd build/library/bytes
        cc -Wall -Werror $host -I. "$src/bytes_host.c" libbytes.a -lm -pthread -o direct
        ./direct
    )
done
