#!/bin/sh
set -eu
src=$(cd "$(dirname "$0")" && pwd)
mkdir -p "$1"
cd "$1"
clang --target=x86_64-pc-windows-msvc -O2 -fno-builtin -c "$src/services.c" -o services.obj
clang --target=x86_64-pc-windows-msvc -O2 -fno-exceptions -c "$src/casts.cpp" -o casts.obj
clang --target=x86_64-pc-windows-msvc -c "$src/dispatch.s" -o dispatch.obj
libs="casts.obj dispatch.obj"
for def in services vcruntime crt kernel32 msvcp advapi peer; do
    llvm-dlltool -m i386:x86-64 -d "$src/$def.def" -l "$def.lib"
    libs="$libs $def.lib"
done
lld-link /dll /nodefaultlib /entry:start /out:services.dll services.obj $libs
"$RELIFT" import --as library --abi "$src/services.toml" services.dll
"$RELIFT" build
cd build/library/svcprobe
grep -q '"host_services"' abi.json
cc -I. -Wall -Werror "$src/services_host.c" libsvcprobe.a -pthread -lm -o host
RELIFT_EMBED_DEBUG_STRINGS=1 ./host 2>debug.log || { cat debug.log >&2; exit 1; }
grep -q 'Win64 debug é' debug.log