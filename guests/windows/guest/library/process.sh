#!/bin/sh
set -eu
src=$(cd "$(dirname "$0")" && pwd)
mkdir -p "$1"
cd "$1"
llvm-dlltool -m i386:x86-64 -d "$src/kernel32.def" -l kernel32.lib
printf 'LIBRARY first.dll\nEXPORTS\n bounce\n' >first.def
llvm-dlltool -m i386:x86-64 -d first.def -l first.lib
clang --target=x86_64-pc-windows-msvc -O2 -DSECOND -c "$src/process.c" -o second.obj
clang --target=x86_64-pc-windows-msvc -O2 -c "$src/process.c" -o first.obj
lld-link /dll /nodefaultlib /entry:start /include:_tls_used /base:0x180000000 /out:second.dll second.obj kernel32.lib first.lib
lld-link /dll /nodefaultlib /entry:start /include:_tls_used /base:0x180000000 /out:first.dll first.obj kernel32.lib second.lib
printf '[library]\nguest="windows"\nroot="first.dll"\npeers=["second.dll"]\nabi="abi.toml"\nnamespace="pair"\n' >relift.toml
printf 'namespace="pair"\n[exports]\nrun="u64()"\n' >abi.toml
"$RELIFT" build
cd build/library/pair
python3 -c 'import json; p=json.load(open("abi.json")); a,b=p["pe_images"]; assert a["base"] == 0x180000000 and b["base"] == (a["base"]+a["size"]+65535)&~65535; assert p["code_slots"] == a["size"]+b["size"]+65536'
cc -std=c11 -I. -Wall -Werror "$src/process_host.c" libpair.a -pthread -lm -o host
./host
