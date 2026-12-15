#!/bin/sh
set -eu
src=$(cd "$(dirname "$0")" && pwd)
mkdir -p "$1"
cd "$1"
cc -shared -nostartfiles -O2 -fPIC -fno-builtin -fno-stack-protector -ftls-model=local-dynamic -Wl,-e,measure,-z,max-page-size=2097152 -o version.so "$src/version.c" -lc -l:ld-linux-x86-64.so.2
readelf -Wr version.so | grep 'R_X86_64_DTPMOD64'
readelf -Wr version.so | grep 'strlen@GLIBC_2.2.5'
sed 's/strlen@GLIBC_2.2.5/strlen@GLIBC_9.9/g' "$src/version.toml" > bad.toml
if "$RELIFT" import --as library --abi bad.toml version.so 2>bad.err; then exit 1; fi
grep 'unbound versioned import libc.so.6!strlen@GLIBC_2.2.5' bad.err
"$RELIFT" import --as library --abi "$src/version.toml" version.so
"$RELIFT" build --crate-type static
cd build/library/version
cc -Wall -Werror -I. "$src/version_host.c" libversion.a -lm -pthread -o direct
./direct