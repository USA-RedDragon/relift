#!/usr/bin/env bash
set -euo pipefail
export SOURCE_DATE_EPOCH=1762560000 LC_ALL=C TZ=UTC
export TMPDIR=$PWD ZIG_GLOBAL_CACHE_DIR=$PWD/global ZIG_LOCAL_CACHE_DIR=$PWD/local
unset CPATH C_INCLUDE_PATH CPLUS_INCLUDE_PATH COMPILER_PATH LIBRARY_PATH CFLAGS CPPFLAGS LDFLAGS MAKEFLAGS
here=$(cd "$(dirname "$0")" && pwd)
source "$here/pinned-zig.sh"
prepare_zig
flags=(-fPIC -DPS4 -D_LIBUNWIND_IS_BAREMETAL=1)
cc=(zig clang --target=x86_64-pc-linux-gnu -fshort-wchar)
(
  cd musl
  ./configure --target=x86_64-scei-ps4 --disable-shared CC="${cc[*]}" \
    CFLAGS="${flags[*]}" --prefix=./ps4
  make -j1 AR='zig ar' RANLIB='zig ranlib' lib/libc.a lib/crt1.o install-headers
)
base=$PWD
cd libunwind
objs=()
for f in libunwind.cpp Unwind-EHABI.cpp Unwind-seh.cpp UnwindLevel1.c UnwindLevel1-gcc-ext.c Unwind-sjlj.c UnwindRegistersRestore.S UnwindRegistersSave.S; do
  case $f in
    *.cpp) opts=(-std=c++14 -fno-exceptions -fno-rtti -nostdinc++) ;;
    *.c) opts=(-std=c99) ;;
    *.S) opts=() ;;
  esac
  "${cc[@]}" "${flags[@]}" -D_LIBUNWIND_IS_NATIVE_ONLY \
    -ffunction-sections -fdata-sections -fvisibility=hidden -nostdinc -Iinclude -isystem "$base/musl/ps4/include" \
    -fmacro-prefix-map=src/= -Qunused-arguments "${opts[@]}" -c "src/$f" -o "$f.o"
  objs+=("$f.o")
done
zig ar rcsD "$base/musl/lib/libunwind.a" "${objs[@]}"
cd "$base"
bash "$here/builtins.sh"
