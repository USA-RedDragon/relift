#!/bin/sh
# Run in a fresh work directory. RELIFT must be an absolute path.
set -eu
src=$(cd "$(dirname "$0")" && pwd)
mkdir -p "$1"
cd "$1"
"${AARCH64_GCC:-aarch64-linux-gnu-gcc}" -shared -nostdlib -O2 -fPIC -Wl,-z,now -o counter.so "$src/counter.c"
readelf -h counter.so | grep 'Entry point.*0x0$'
readelf -Wr counter.so | grep R_AARCH64_RELATIVE
readelf -WS counter.so | grep '\.bss '
sed '/^notify =/d' "$src/api.toml" > denied.toml
if "$RELIFT" import --as library --abi denied.toml counter.so 2>denied.err; then exit 1; fi
grep 'unsupported import notify' denied.err
"$RELIFT" import --as library --abi "$src/api.toml" counter.so
"$RELIFT" info
if "$RELIFT" run 2>run.err; then exit 1; fi
grep 'header' run.err
"$RELIFT" build --crate-type shared,static
cd build/library/demo
nm -D --defined-only libdemo.so
readelf -d libdemo.so | grep NEEDED
if nm -D --defined-only libdemo.so | awk '{print $3}' | grep -v '^demo_'; then exit 1; fi
if readelf -d libdemo.so | grep NEEDED | grep -Ev '\[(libc|libm|ld-linux)[.-]'; then exit 1; fi
cc -Wall -Werror -I. "$src/host.c" -DDYNAMIC -ldl -o dynamic
./dynamic
cc -Wall -Werror -I. "$src/host.c" libdemo.a -lm -pthread -o direct
./direct
c++ -std=c++11 -Wall -Werror -fsyntax-only -x c++ demo.h
if nm -g libdemo.a | grep -E '(__start_relift|__stop_relift| rl_| linux_)'; then exit 1; fi
