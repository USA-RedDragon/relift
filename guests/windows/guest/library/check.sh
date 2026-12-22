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
"$RELIFT" build --progress json 2>progress.log || { cat progress.log >&2; exit 1; }
grep -q 'discovering code' progress.log
python3 - <<'PY'
import json
events = [json.loads(line) for line in open('progress.log') if line.startswith('{')]
rows = [e for e in events if e['stage'] == 'analyze']
assert rows and rows[0]['done'] == 0 and rows[-1]['done'] is None, events
assert any(e['done'] for e in rows) and all(e['total'] is None for e in rows), events
PY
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
mkdir -p 'folder mod/nested'
printf '%s\n' 'unsigned relift_single_mod_probe(unsigned x) { return x + 91; }' > single.c
printf '%s\n' 'unsigned relift_folder_mod_probe(unsigned x) { return x * 7; }' > 'folder mod/nested/filter.c'
"$RELIFT" build --mods single.c --mods 'folder mod' --mods redirect.toml
lib=build/library/winprobe
for artifact in "$lib/libwinprobe.so" "$lib/libwinprobe.a"; do
    nm "$artifact" > symbols.log
    grep -Eq ' [Tt] relift_single_mod_probe$' symbols.log
    grep -Eq ' [Tt] relift_folder_mod_probe$' symbols.log
done
cc -DREDIRECT -I"$lib" -Wall -Werror "$src/host.c" "$lib/libwinprobe.a" -lm -pthread -o redirect
./redirect
python3 -c 'from pathlib import Path; p=Path("mods.lock"); p.write_text(p.read_text().replace("sha256 = \"", "sha256 = \"0"))'
if "$RELIFT" build --mods redirect.toml; then exit 1; fi
python3 "$src/redirect.py"
python3 "$src/multiple.py" "$src"
