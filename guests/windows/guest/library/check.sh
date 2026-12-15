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
# A runtime header change must not recompile all the DLL's mapped bytes.
test -s obj/image.c
grep -q 'extern const uint8_t embed_segment_' obj/bridge.c
nm -D --defined-only libwinprobe.so
cc -I. -Wall -Werror "$src/host.c" -L. -lwinprobe -Wl,-rpath,'$ORIGIN' -o host
./host
cd ../../..
python3 "$src/redirect.py"
"$RELIFT" build --mods redirect.toml
lib=build/library/winprobe
cc -DREDIRECT -I"$lib" -Wall -Werror "$src/host.c" "$lib/libwinprobe.a" -lm -pthread -o redirect
./redirect
python3 -c 'from pathlib import Path; p=Path("mods.lock"); p.write_text(p.read_text().replace("sha256 = \"", "sha256 = \"0"))'
if "$RELIFT" build --mods redirect.toml; then exit 1; fi
python3 "$src/redirect.py"
python3 "$src/multiple.py" "$src"
