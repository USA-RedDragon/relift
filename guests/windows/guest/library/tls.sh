#!/bin/sh
set -eu
src=$(cd "$(dirname "$0")" && pwd)
mkdir -p "$1"
cd "$1"
clang --target=x86_64-pc-windows-msvc -O2 -c "$src/tls.c" -o tls.obj
llvm-dlltool -m i386:x86-64 -d "$src/events.def" -l events.lib
llvm-dlltool -m i386:x86-64 -d "$src/kernel32.def" -l kernel32.lib
lld-link /dll /nodefaultlib /entry:start /include:_tls_used /out:tls.dll tls.obj events.lib kernel32.lib
# Optional oracle: the default lifted test needs neither Wine nor MinGW.
root=$PWD
if [ "${CHECK_WINE:-0}" = 1 ]; then
    x86_64-w64-mingw32-gcc -Wall -Werror -shared "$src/tls_events.c" -o events.dll -Wl,--out-implib,events.a
    x86_64-w64-mingw32-gcc -Wall -Werror "$src/tls_wine.c" events.a -o oracle.exe
    wine oracle.exe > wine.txt
    tr -d '\r' < wine.txt > oracle.txt
fi
"$RELIFT" import --as library --abi "$src/tls.toml" tls.dll
"$RELIFT" build
cd build/library/tlsprobe
grep -q "image-sized static TLS" abi.json
cc -I. -Wall -Werror "$src/tls_host.c" libtlsprobe.a -pthread -lm -o host
./host > lifted.txt
if [ "${CHECK_WINE:-0}" = 1 ]; then
    grep '^[0-9]' lifted.txt > events.txt
    diff -u "$root/oracle.txt" events.txt
fi
cat lifted.txt
