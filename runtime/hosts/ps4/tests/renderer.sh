#!/bin/sh
# Linux x86-64 command recording test. BUILD contains the PSBC-generated shaders.c.
set -eu
: "${OPENGNM:?absolute path to patched opengnm}" "${BUILD:?absolute build directory}"
tests=$(cd "$(dirname "$0")" && pwd)
host=$(dirname "$tests")
runtime=$(cd "$host/../.." && pwd)
work=$(mktemp -d "$BUILD/renderer.XXXXXXXX")
trap 'rm -rf -- "$work"' EXIT
export TMPDIR=$work

# A cross build may be using OPENGNM concurrently. Never change its configuration
# or reuse its object files in this native process.
# Build the same Orbis packet writers as the target, not the generic driver
# or its hardware initialization tables. Only the system calls are stand-ins.
tar -C "$OPENGNM" --exclude='*.o' --exclude=hwinit_sequences.h --exclude=driver_generic.c \
    -cf "$work/src.tar" include src Makefile config.generic.mak
tar -C "$work" -xf "$work/src.tar"
cp "$work/config.generic.mak" "$work/config.mak"
make -C "$work" lib PLATFORM=orbis \
    CFLAGS='-std=c11 -Iinclude -Isrc -O1 -fno-strict-aliasing -ffunction-sections -fdata-sections -DOPENGNM_ORBIS'
clang -std=c11 -O1 -g -D_GNU_SOURCE -DRL_BUILDING_RUNTIME -DRL_NO_DEBUG_STUB -DRL_CHECKS \
    -Wall -Wextra -Werror -fsanitize=address,undefined -fno-omit-frame-pointer \
    -I"$tests" -I"$work/include" -I"$host" -iquote "$BUILD" \
    -I"$runtime/core/include" -I"$runtime/core" -I"$runtime/cpus/ppc/include" \
    -I"$runtime/guests/gc" -I"$runtime/../gpus/flipperc/include" \
    "$host/gxgnm.c" "$tests/renderer.c" "$runtime/guests/gc/gxcopy.c" "$BUILD/shaders.c" \
    -Wl,--gc-sections "$work/libopengnm.a" -lm -o "$work/renderer"
UBSAN_OPTIONS=halt_on_error=1 "$work/renderer"
