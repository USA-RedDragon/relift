#!/bin/sh
set -eu
src=$(cd "$(dirname "$0")" && pwd)
mkdir -p "$1"
cd "$1"
mkdir -p drive/relift
printf abcdef >drive/relift/Data.bin
printf secret >outside
ln -sfn .. drive/link
printf 'LIBRARY kernel32.dll\nEXPORTS\n CreateProcessW\n CreateFileW\n ReadFile\n CloseHandle\n GetFileSize\n GetFileSizeEx\n GetFileAttributesW\n SetFilePointerEx\n FindFirstFileW\n FindNextFileW\n FindClose\n GetLastError\n' >files.def
printf 'LIBRARY version.dll\nEXPORTS\n GetFileVersionInfoSizeA\n GetFileVersionInfoA\n GetFileVersionInfoSizeExW\n GetFileVersionInfoExW\n VerQueryValueA\n VerQueryValueW\n' >version.def
llvm-dlltool -m i386:x86-64 -d files.def -l files.lib
llvm-dlltool -m i386:x86-64 -d version.def -l version.lib
llvm-rc /FO version.res "$src/version.rc"
clang --target=x86_64-pc-windows-msvc -O2 -c "$src/files.c" -o files.obj
lld-link /dll /nodefaultlib /entry:start /base:0x10000 /out:probe.dll files.obj files.lib version.lib version.res
cp probe.dll drive/relift/probe.dll
printf '[library]\nguest="windows"\nroot="probe.dll"\nabi="abi.toml"\nnamespace="fileprobe"\n' >relift.toml
printf 'namespace="fileprobe"\n[exports]\nrun="u64()"\n' >abi.toml
if [ "${2:-}" = --prepare ]; then exit 0; fi
"$RELIFT" build
cc -std=c11 -Wall -Werror -Ibuild/library/fileprobe "$src/files_host.c" build/library/fileprobe/libfileprobe.a -pthread -lm -o host
./host
