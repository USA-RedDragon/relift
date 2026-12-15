#!/bin/sh
set -eu
src=$(cd "$(dirname "$0")" && pwd)
mkdir -p "$1"
cd "$1"
for ns in alpha beta; do
    mkdir "$ns"
    (cd "$ns"
     cc -shared -nostartfiles -O2 -fPIC -Wl,-Bsymbolic -o "$ns.so" "$src/lookup.c" -lc
     service=runtime
     if [ "$ns" = beta ]; then service="u64(u64,u64)"; fi
     cat >api.toml <<EOF
namespace = "$ns"
[dependencies]
"libc.so.6" = ["dladdr@GLIBC_2.34"]
[exports]
locate = "u64(u64,u64)"
[imports]
"dladdr@GLIBC_2.34" = "$service"
EOF
     "$RELIFT" import --as library --abi api.toml "$ns.so"
     "$RELIFT" build --crate-type static)
done
cc -Wall -Werror -Ialpha/build/library/alpha -Ibeta/build/library/beta "$src/lookup_host.c" \
    alpha/build/library/alpha/libalpha.a beta/build/library/beta/libbeta.a -lm -pthread -o direct
./direct
