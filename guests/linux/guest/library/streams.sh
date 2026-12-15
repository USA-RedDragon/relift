#!/bin/sh
set -eu
src=$(cd "$(dirname "$0")" && pwd)
mkdir -p "$1"
cd "$1"
cc -shared -nostartfiles -O2 -fPIC -fno-builtin -fno-stack-protector -o streams.so "$src/streams.c" -lc
readelf -Wr streams.so | grep 'GLOB_DAT.*stdin@GLIBC_2.2.5'
"$RELIFT" import --as library --abi "$src/streams.toml" streams.so
"$RELIFT" build --crate-type static
cd build/library/streams
cc -Wall -Werror -I. "$src/streams_host.c" libstreams.a -lm -pthread -o direct
./direct
