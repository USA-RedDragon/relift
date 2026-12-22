#!/usr/bin/env bash
# Build relift's in-browser C toolchain: clang, wasm-ld and a wasm32-wasip1
# sysroot, themselves compiled to wasm32-wasip1.
# Usage: build.sh WORKDIR [STAGE...]   (default: every stage)
# Stages, each resumable (a stamp in WORKDIR/stamps skips a finished one):
#   fetch    download and verify the pinned sources
#   native   native clang, lld and tablegen from the pinned LLVM (the bootstrap compiler)
#   sysroot  compiler-rt builtins and wasi-libc for wasm32-wasip1
#   libcxx   libc++ and libc++abi for wasm32-wasip1 (to build clang itself)
#   wasm     clang and wasm-ld as wasm32-wasip1 modules
#   pack     the zstd archive and manifest.json in WORKDIR/out
# Host needs: a C++17 compiler (gcc or clang), cmake, ninja, python3, curl, tar, xz, zstd.
# Everything else comes from the sources pinned in pins.env.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
. "$here/pins.env"
work=$(mkdir -p "${1:?work dir}" && cd "$1" && pwd)
shift
stages=("$@")
[ ${#stages[@]} -gt 0 ] || stages=(fetch native sysroot libcxx wasm pack)
jobs=${JOBS:-$(nproc)}
src=$work/src
llvm=$src/llvm-project-$LLVM_VERSION.src
libc=$src/wasi-libc
nat=$work/native
sysroot=$work/sysroot
res=$work/resource
mkdir -p "$work/stamps" "$work/dl" "$src"
export SOURCE_DATE_EPOCH=${SOURCE_DATE_EPOCH:-1767225600}

stage() {
  local name=$1
  [[ " ${stages[*]} " == *" $name "* ]] || return 1
  [ ! -f "$work/stamps/$name" ] || { echo "== $name: done"; return 1; }
  echo "== $name"
  return 0
}
done_stage() { touch "$work/stamps/$1"; }

fetch() {
  local url=$1 sum=$2 out=$3
  if ! echo "$sum  $out" | sha256sum -c - >/dev/null 2>&1; then
    curl -fsSL --retry 3 --retry-all-errors -o "$out.part" "$url"
    echo "$sum  $out.part" | sha256sum -c -
    mv "$out.part" "$out"
  fi
}

if stage fetch; then
  fetch "$LLVM_URL" "$LLVM_SHA256" "$work/dl/llvm.tar.xz"
  fetch "$WASI_LIBC_URL" "$WASI_LIBC_SHA256" "$work/dl/wasi-libc.tar.gz"
  rm -rf "$llvm" "$libc"
  tar -xf "$work/dl/llvm.tar.xz" -C "$src"
  mkdir -p "$libc"
  tar -xzf "$work/dl/wasi-libc.tar.gz" -C "$libc" --strip-components=1
  for p in "$here"/patches/llvm-*.patch; do
    [ -e "$p" ] || continue
    patch -d "$llvm" -p1 <"$p"
  done
  done_stage fetch
fi
[ -d "$llvm" ] || { echo "run the fetch stage first" >&2; exit 1; }

if stage native; then
  cmake -S "$llvm/llvm" -B "$nat" -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DLLVM_ENABLE_PROJECTS="clang;lld" -DLLVM_TARGETS_TO_BUILD="WebAssembly" \
    -DLLVM_INCLUDE_TESTS=OFF -DLLVM_INCLUDE_BENCHMARKS=OFF -DLLVM_INCLUDE_EXAMPLES=OFF \
    -DCLANG_INCLUDE_TESTS=OFF -DCLANG_ENABLE_ARCMT=OFF -DCLANG_ENABLE_STATIC_ANALYZER=OFF \
    -DLLVM_ENABLE_ASSERTIONS=OFF -DLLVM_ENABLE_ZLIB=OFF -DLLVM_ENABLE_ZSTD=OFF \
    -DLLVM_ENABLE_LIBXML2=OFF -DLLVM_ENABLE_TERMINFO=OFF -DLLVM_ENABLE_LIBEDIT=OFF \
    -DLLVM_INSTALL_UTILS=OFF -DCMAKE_INSTALL_PREFIX="$work/native-install"
  ninja -C "$nat" -j"$jobs" clang lld llvm-ar llvm-ranlib llvm-nm llvm-objcopy llvm-strip \
    llvm-tblgen llvm-min-tblgen clang-tblgen clang-resource-headers
  done_stage native
fi

# The bootstrap tools; an absolute path each so no later step sees the host's.
cc=$nat/bin/clang
ar=$nat/bin/llvm-ar
ranlib=$nat/bin/llvm-ranlib
nm=$nat/bin/llvm-nm
export PATH="$nat/bin:$PATH"
target=$TARGET
wasm_cpu=-mcpu=generic

if stage sysroot; then
  rm -rf "$work/builtins" "$work/wasi-libc-build" "$sysroot"
  cmake -S "$llvm/runtimes" -B "$work/builtins" -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_SYSTEM_NAME=Generic -DCMAKE_SYSTEM_PROCESSOR=wasm32 \
    -DCMAKE_C_COMPILER="$cc" -DCMAKE_CXX_COMPILER="$nat/bin/clang++" -DCMAKE_ASM_COMPILER="$cc" \
    -DCMAKE_AR="$ar" -DCMAKE_RANLIB="$ranlib" -DCMAKE_NM="$nm" \
    -DCMAKE_C_COMPILER_TARGET=$target -DCMAKE_CXX_COMPILER_TARGET=$target -DCMAKE_ASM_COMPILER_TARGET=$target \
    -DCMAKE_TRY_COMPILE_TARGET_TYPE=STATIC_LIBRARY -DCMAKE_C_FLAGS="$wasm_cpu -O2 -ffile-prefix-map=$work=." \
    -DCMAKE_ASM_FLAGS="$wasm_cpu" \
    -DLLVM_ENABLE_RUNTIMES=compiler-rt -DCOMPILER_RT_BUILD_BUILTINS=ON -DCOMPILER_RT_BUILD_SANITIZERS=OFF \
    -DCOMPILER_RT_BUILD_XRAY=OFF -DCOMPILER_RT_BUILD_LIBFUZZER=OFF -DCOMPILER_RT_BUILD_PROFILE=OFF \
    -DCOMPILER_RT_BUILD_MEMPROF=OFF -DCOMPILER_RT_BUILD_ORC=OFF -DCOMPILER_RT_BUILD_CTX_PROFILE=OFF \
    -DCOMPILER_RT_BAREMETAL_BUILD=ON -DCOMPILER_RT_DEFAULT_TARGET_ONLY=ON \
    -DCOMPILER_RT_INCLUDE_TESTS=OFF -DCOMPILER_RT_EXCLUDE_ATOMIC_BUILTIN=ON \
    -DLLVM_INCLUDE_TESTS=OFF -DCMAKE_INSTALL_PREFIX="$work/builtins-install"
  ninja -C "$work/builtins" -j"$jobs"
  builtins=$(find "$work/builtins" -name 'libclang_rt.builtins*.a' | head -1)
  [ -n "$builtins" ] || { echo "no builtins library built" >&2; exit 1; }
  cp "$builtins" "$work/libclang_rt.builtins-wasm32.a"
  cmake -S "$libc" -B "$work/wasi-libc-build" -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_C_COMPILER="$cc" -DCMAKE_ASM_COMPILER="$cc" -DCMAKE_AR="$ar" -DCMAKE_RANLIB="$ranlib" -DCMAKE_NM="$nm" \
    -DTARGET_TRIPLE=$target -DBUILTINS_LIB="$work/libclang_rt.builtins-wasm32.a" \
    -DCMAKE_C_FLAGS="$wasm_cpu" -DCMAKE_ASM_FLAGS="$wasm_cpu" \
    -DBUILD_SHARED=OFF -DBUILD_TESTS=OFF -DSETJMP=OFF -DCMAKE_INSTALL_PREFIX="$sysroot"
  ninja -C "$work/wasi-libc-build" -j"$jobs" install
  rm -rf "$res"
  mkdir -p "$res/lib/wasm32-unknown-wasip1"
  cp "$work/libclang_rt.builtins-wasm32.a" "$res/lib/wasm32-unknown-wasip1/libclang_rt.builtins.a"
  done_stage sysroot
fi


buildroot=$work/buildroot
tcfile=$work/wasi-toolchain.cmake
cat >"$tcfile" <<EOF
set(CMAKE_SYSTEM_NAME WASI)
set(CMAKE_SYSTEM_PROCESSOR wasm32)
list(APPEND CMAKE_MODULE_PATH "$libc/cmake")
set(CMAKE_C_COMPILER $cc)
set(CMAKE_CXX_COMPILER $nat/bin/clang++)
set(CMAKE_ASM_COMPILER $cc)
set(CMAKE_AR $ar)
set(CMAKE_RANLIB $ranlib)
set(CMAKE_NM $nm)
set(CMAKE_C_COMPILER_TARGET $target)
set(CMAKE_CXX_COMPILER_TARGET $target)
set(CMAKE_ASM_COMPILER_TARGET $target)
set(CMAKE_ASM_FLAGS_INIT $wasm_cpu)
set(CMAKE_SYSROOT $buildroot)
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
EOF
wasm_flags="$wasm_cpu -O2 -ffile-prefix-map=$work=. -D_WASI_EMULATED_MMAN"

if stage libcxx; then
  rm -rf "$buildroot" "$work/libcxx"
  cp -a "$sysroot" "$buildroot"
  mkdir -p "$nat/lib/clang/${LLVM_VERSION%%.*}/lib/wasm32-unknown-wasip1"
  cp "$work/libclang_rt.builtins-wasm32.a" "$nat/lib/clang/${LLVM_VERSION%%.*}/lib/wasm32-unknown-wasip1/libclang_rt.builtins.a"
  cmake -S "$llvm/runtimes" -B "$work/libcxx" -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_TOOLCHAIN_FILE="$tcfile" -DCMAKE_C_FLAGS="$wasm_flags" -DCMAKE_CXX_FLAGS="$wasm_flags" \
    -DLLVM_ENABLE_RUNTIMES="libcxx;libcxxabi" -DLLVM_INCLUDE_TESTS=OFF \
    -DLIBCXX_ENABLE_THREADS=ON -DLIBCXX_BUILD_EXTERNAL_THREAD_LIBRARY=ON -DLIBCXXABI_BUILD_EXTERNAL_THREAD_LIBRARY=ON -DLIBCXX_ENABLE_EXPERIMENTAL_LIBRARY=OFF -DLIBCXX_ABI_VERSION=2 -DLIBCXXABI_SILENT_TERMINATE=ON -DLIBCXX_ENABLE_SHARED=OFF \
    -DLIBCXX_ENABLE_EXCEPTIONS=OFF -DLIBCXXABI_ENABLE_EXCEPTIONS=OFF -DLIBCXXABI_ENABLE_THREADS=ON \
    -DLIBCXXABI_ENABLE_SHARED=OFF -DLIBCXXABI_USE_LLVM_UNWINDER=OFF -DLIBCXX_USE_COMPILER_RT=ON \
    -DLIBCXXABI_USE_COMPILER_RT=ON -DLIBCXX_HAS_MUSL_LIBC=ON -DLIBCXX_ENABLE_ABI_LINKER_SCRIPT=OFF \
    -DLIBCXX_INCLUDE_BENCHMARKS=OFF -DLIBCXX_ENABLE_LOCALIZATION=ON -DLIBCXX_ENABLE_FILESYSTEM=ON \
    -DLIBCXX_LIBDIR_SUFFIX=/$target -DLIBCXXABI_LIBDIR_SUFFIX=/$target -DCMAKE_INSTALL_PREFIX="$buildroot"
  ninja -C "$work/libcxx" -j"$jobs" install
  done_stage libcxx
fi

if stage wasm; then
  rm -rf "$work/wasm"
  printf 'int __cxa_thread_atexit(void (*f)(void *), void *o, void *d) { (void)f; (void)o; (void)d; return 0; }\n' >"$work/thread-atexit.c"
  "$cc" --target=$target "$wasm_cpu" -O2 -c "$work/thread-atexit.c" -o "$work/thread-atexit.o"
  cmake -S "$llvm/llvm" -B "$work/wasm" -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_TOOLCHAIN_FILE="$tcfile" -DCMAKE_C_FLAGS="$wasm_flags" \
    -DCMAKE_CXX_FLAGS="$wasm_flags -fno-exceptions" \
    -DCMAKE_EXE_LINKER_FLAGS="$work/thread-atexit.o -lwasi-emulated-mman -Wl,-z,stack-size=8388608,--stack-first -Wl,--initial-memory=134217728 -Wl,--max-memory=4294967296" \
    -DLLVM_NATIVE_TOOL_DIR="$nat/bin" -DLLVM_HOST_TRIPLE=wasm32-unknown-wasip1 \
    -DLLVM_DEFAULT_TARGET_TRIPLE=wasm32-unknown-wasip1 -DLLVM_TARGET_ARCH=wasm32 \
    -DLLVM_ENABLE_PROJECTS="clang;lld" -DLLVM_TARGETS_TO_BUILD="WebAssembly" \
    -DLLVM_INCLUDE_TESTS=OFF -DLLVM_INCLUDE_BENCHMARKS=OFF -DLLVM_INCLUDE_EXAMPLES=OFF -DLLVM_INCLUDE_UTILS=OFF \
    -DLLVM_INCLUDE_DOCS=OFF -DCLANG_INCLUDE_TESTS=OFF -DCLANG_ENABLE_ARCMT=OFF -DCLANG_ENABLE_STATIC_ANALYZER=OFF \
    -DCLANG_BUILD_TOOLS=ON -DLLVM_ENABLE_THREADS=OFF -DLLVM_BUILD_STATIC=ON -DLLVM_BUILD_LLVM_DYLIB=OFF -DHAVE_LIBPTHREAD=OFF -DLLVM_ENABLE_PLUGINS=OFF -DLLVM_ENABLE_PIC=OFF \
    -DLLVM_ENABLE_ZLIB=OFF -DLLVM_ENABLE_ZSTD=OFF -DLLVM_ENABLE_LIBXML2=OFF -DLLVM_ENABLE_TERMINFO=OFF \
    -DLLVM_ENABLE_LIBEDIT=OFF -DLLVM_ENABLE_BACKTRACES=OFF -DLLVM_ENABLE_CRASH_OVERRIDES=OFF \
    -DLLVM_ENABLE_ASSERTIONS=OFF -DLLVM_BUILD_TOOLS=OFF -DLLVM_ENABLE_LIBPFM=OFF \
    -DCLANG_DEFAULT_LINKER=wasm-ld -DCLANG_DEFAULT_RTLIB=compiler-rt -DCLANG_DEFAULT_UNWINDLIB=none \
    -DCLANG_ENABLE_OBJC_REWRITER=OFF -DCLANG_PLUGIN_SUPPORT=OFF
  ninja -C "$work/wasm" -j"$jobs" clang lld
  done_stage wasm
fi

if stage pack; then
  out=$work/out
  rm -rf "$out"
  stage_dir=$out/relift-llvm-wasm
  mkdir -p "$stage_dir/bin" "$stage_dir/sysroot" "$stage_dir/resource"
  cp "$work/wasm/bin/clang" "$stage_dir/bin/clang.wasm"
  cp "$work/wasm/bin/lld" "$stage_dir/bin/wasm-ld.wasm"
  cp -r "$sysroot"/. "$stage_dir/sysroot/"
  rm -rf "$stage_dir/sysroot/share" "$stage_dir/sysroot/lib/wasm32-wasip1/"*.o.d
  cp -r "$nat/lib/clang/${LLVM_VERSION%%.*}/include" "$stage_dir/resource/include"
  mkdir -p "$stage_dir/resource/lib/wasm32-unknown-wasip1"
  cp "$work/libclang_rt.builtins-wasm32.a" "$stage_dir/resource/lib/wasm32-unknown-wasip1/libclang_rt.builtins.a"
  cp "$llvm/LICENSE.TXT" "$stage_dir/LICENSE-LLVM.TXT"
  python3 "$here/wasi-notices.py" "$work/dl/wasi-libc.tar.gz" "$WASI_LIBC_SHA256" \
    "$WASI_LIBC_COMMIT" "$stage_dir/sysroot/licenses/wasi-libc"
  python3 - "$stage_dir" "$LLVM_VERSION" "$TARGET" "$TOOLCHAIN_REVISION" "$WASI_LIBC_COMMIT" <<'PY'
import hashlib, json, os, sys
root, llvm, target, rev, libc = sys.argv[1:6]
files = []
for dp, dn, fn in os.walk(root):
    dn.sort()
    for f in sorted(fn):
        p = os.path.join(dp, f)
        rel = os.path.relpath(p, root)
        if rel == 'manifest.json':
            continue
        data = open(p, 'rb').read()
        files.append({'path': rel, 'size': len(data), 'sha256': hashlib.sha256(data).hexdigest()})
files.sort(key=lambda x: x['path'])
m = {'version': '%s-r%s' % (llvm, rev), 'llvm': llvm, 'wasi_libc': libc, 'target': target,
     'clang': 'bin/clang.wasm', 'wasm_ld': 'bin/wasm-ld.wasm', 'sysroot': 'sysroot',
     'resource_dir': 'resource', 'files': files}
open(os.path.join(root, 'manifest.json'), 'w').write(json.dumps(m, indent=1) + '\n')
PY
  mkdir -p "$out/release"
  archive=$out/release/relift-llvm-wasm-$LLVM_VERSION-r$TOOLCHAIN_REVISION.tar.zst
  tar --sort=name --owner=0 --group=0 --numeric-owner --mtime="@$SOURCE_DATE_EPOCH" \
    -C "$out" -cf - relift-llvm-wasm | zstd -19 --long=27 -T0 -q -o "$archive"
  sha256sum "$archive"
  ls -l "$out/release"
  done_stage pack
fi
