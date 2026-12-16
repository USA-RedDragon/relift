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
            flags="-D_FORTIFY_SOURCE=3 -DCHECKED"
            abi=bytes_chk.toml
            host=-DCHECKED
        fi
        cc -shared -nostartfiles -O2 -fPIC -fno-builtin -fno-stack-protector $flags -o bytes.so "$src/bytes.c" -lc
        # The ABI lists every versioned import the compiler left in the library,
        # so what a given gcc or clang emits (memmove, __memcpy_chk, ...) is
        # never a fixed list; relift must bind each one or the import fails.
        imports=$(readelf -W --dyn-syms bytes.so | awk '$7 == "UND" && $8 ~ /@/ { print $8 }' | sort -u)
        {
            cat "$src/$abi"
            printf '[dependencies]\n"libc.so.6" = ['
            echo "$imports" | sed 's/.*/"&"/' | paste -sd, | sed 's/,/, /g'
            printf ']\n[imports]\n'
            echo "$imports" | sed 's/.*/"&" = "runtime"/'
        } > abi.toml
        echo "bytes imports ($variant): $(echo $imports)"
        "$RELIFT" import --as library --abi abi.toml bytes.so
        "$RELIFT" build --crate-type static
        cd build/library/bytes
        cc -Wall -Werror $host -I. "$src/bytes_host.c" libbytes.a -lm -pthread -o direct
        ./direct
    )
done
