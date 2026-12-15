#!/bin/sh
set -eu
src=$(cd "$(dirname "$0")" && pwd)
mkdir -p "$1"
cd "$1"
clang --target=x86_64-pc-windows-msvc -O2 -c "$src/sample.c" -o sample.obj
for dll in notify late; do
    llvm-dlltool -m i386:x86-64 -d "$src/$dll.def" -l "$dll.lib"
done
lld-link /dll /nodefaultlib /entry:start /out:sample.dll sample.obj notify.lib late.lib /delayload:late.dll
"$RELIFT" import --as library --abi "$src/api.toml" sample.dll
"$RELIFT" info
"$RELIFT" build
cd build/library/winprobe
readelf -d libwinprobe.so | grep NEEDED
nm -D --defined-only libwinprobe.so
cc -I. -Wall -Werror "$src/host.c" -L. -lwinprobe -Wl,-rpath,'$ORIGIN' -o host
./host
