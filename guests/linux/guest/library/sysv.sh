#!/bin/sh
# Use a fresh directory. No dependency is available at run time.
set -eu
src=$(cd "$(dirname "$0")" && pwd)
mkdir -p "$1"
cd "$1"
cc -shared -nostdlib -O2 -fPIC -Wl,-soname,libblend.so -o libblend.so "$src/peer.c"
cc -shared -nostdlib -O2 -fPIC -Wl,-z,now -o sysv.so "$src/sysv.c" -L. -lblend
readelf -d sysv.so | grep 'NEEDED.*libblend.so'
mv libblend.so link-only.so
"$RELIFT" import --as library --abi "$src/sysv.toml" sysv.so
"$RELIFT" build --crate-type shared,static
cd build/library/sysv
cc -Wall -Werror -I. "$src/sysv_host.c" libsysv.a -lm -pthread -o direct
./direct
cc -Wall -Werror -I. "$src/sysv_host.c" -L. -lsysv -Wl,-rpath,'$ORIGIN' -o dynamic
./dynamic
cd ../../..
python3 -I "$src/redirect.py"
"$RELIFT" build --mods redirect.toml --crate-type static
lib=build/library/sysv
cc -DREDIRECT -I"$lib" -Wall -Werror "$src/sysv_host.c" "$lib/libsysv.a" -lm -pthread -o redirect
./redirect
python3 -c 'from pathlib import Path; p=Path("mods.lock"); p.write_text(p.read_text().replace("sha256 = \"", "sha256 = \"0"))'
if "$RELIFT" build --mods redirect.toml; then exit 1; fi
