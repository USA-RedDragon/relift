#!/bin/sh
# The APK loads the runtime with dlopen. Neither initial-exec TLS nor a lazy
# TLS resolver in a signal handler is valid here. Check the real Android object.
set -eu
rt=$(cd "$(dirname "$0")/../../.." && pwd)
: "${ANDROID_NDK_ROOT:?set ANDROID_NDK_ROOT to the Android NDK}"
bin=$ANDROID_NDK_ROOT/toolchains/llvm/prebuilt/linux-x86_64/bin
d=$(mktemp -d "${TMPDIR:?}/native-tls.XXXXXX")
trap 'rm -rf "$d"' EXIT
"$bin/aarch64-linux-android30-clang" -std=c11 -fPIC -O2 -D_GNU_SOURCE -DRL_BUILDING_RUNTIME \
    -I"$rt/core/include" -I"$rt/core" -I"$rt/cpus/arm64/include" -c "$rt/cpus/arm64/native.c" -o "$d/native.o"
"$bin/llvm-readelf" -rW "$d/native.o" > "$d/relocs"
if grep -E 'TLSIE|TLSDESC|__tls_get_addr|__emutls_get_address' "$d/relocs"; then
    echo 'Android native thread lookup must not require ELF TLS' >&2
    exit 1
fi
