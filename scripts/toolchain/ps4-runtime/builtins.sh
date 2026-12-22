#!/usr/bin/env bash
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
base=$PWD
cd crt/lib/builtins
ziglib=$(zig env | awk -F'"' '/^    \.lib_dir =/ {print $2}')
test -f "$ziglib/include/cpuid.h"
objects=()
while read -r src; do
  name=${src##*/}
  [[ $src != cpu_model/x86.c ]] || name=cpu_model.c
  zig clang --target=x86_64-scei-ps4 -Qunused-arguments -O2 -fPIC -fvisibility=hidden \
    -fno-builtin -fno-stack-protector -ffreestanding -nostdinc -I. \
    -isystem "$base/musl/ps4/include" -I"$base/libunwind/include" \
    -MMD -MF "$name.d" -idirafter "$ziglib/include" -ffile-prefix-map="$base/"= -c "$src" -o "$name.o"
  objects+=("$name.o")
done < "$here/builtins.list"
[[ ${#objects[@]} == 157 ]]
zig ar rcsD "$base/musl/lib/libclang_rt.builtins.a" "${objects[@]}"
