#!/bin/sh
# An immediate that names the middle of an instruction is no entry.
set -eu
src=$(cd "$(dirname "$0")" && pwd)
mkdir -p "$1"
cd "$1"
link() {
    clang --target=x86_64-pc-windows-msvc -O2 -DIMM="$1" -c "$src/collide.c" -o collide.obj
    lld-link /dll /nodefaultlib /entry:start /out:collide.dll collide.obj
}
link 0x11111111
# The movabs of the multiplier: aim at its immediate's first byte.
at=$(llvm-objdump -d --no-show-raw-insn collide.dll | awk '/movabs/ {sub(":", "", $1); print $1; exit}')
imm=$(printf '0x%x' $((0x$at - 0x180000000 + 0x10000 + 2)))
link "$imm"
llvm-objdump -d --no-show-raw-insn collide.dll | grep -A3 '<call_paged>:' | grep -q 'leaq.*# 0x18000[0-9a-f]000 ' || { echo "paged is not taken by lea at a page"; exit 1; }
llvm-objdump -d collide.dll | grep -q "$(printf '%x' $((imm)))" || { echo "immediate $imm not in code"; exit 1; }
"$RELIFT" import --as library --abi "$src/collide.toml" collide.dll
"$RELIFT" build
grep -q '"unlifted"' build/library/collide/abi.json
# A second build of unchanged input compiles nothing again.
before=$(stat -c %y build/library/collide/obj/part0.o)
"$RELIFT" build
[ "$(stat -c %y build/library/collide/obj/part0.o)" = "$before" ] || { echo "unchanged rebuild recompiled lifted code"; exit 1; }
cd build/library/collide
cat > host.c <<EOF
#include "collide.h"
#include <assert.h>
#include <stdio.h>
int main(void)
{
    collide_instance *a;
    collide_config cfg = {.size = sizeof cfg, .version = COLLIDE_ABI};
    assert(!collide_open(&cfg, &a));
    uint64_t r, y = 5 * 0x12345678caull + 0x1122334455667788ull;
    assert(!collide_call_mixed(a, 5, &r) && r == (y ^ $imm ^ (y >> 7)) + 3);
    assert(!collide_call_table_rva(a, &r) && r);
    assert(!collide_call_call_paged(a, 5, &r) && r == 16);
    assert(!collide_close(a));
    puts("collide: mid-instruction immediates, .text tables and page-aligned callbacks OK");
}
EOF
cc -I. -Wall -Werror host.c libcollide.a -pthread -lm -o host
./host