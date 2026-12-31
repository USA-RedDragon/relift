#!/usr/bin/env bash
set -euo pipefail

out=$(python3 -c 'import os,sys; print(os.path.realpath(sys.argv[1]))' "${1:?private output directory required}")
host=${2:-linux-x64}
root=$(realpath -- "$(dirname -- "$0")/../..")
source "$root/scripts/ci/sha256.sh"
cd "$root"
source scripts/ci/screenfx-target.sh "$host"
bash scripts/ci/build-rustlib.sh screenfx "$out" "$host"
test -s "$out/librelift_screenfx.a"
cd "$out"
ci_sha256 --check --strict SHA256SUMS
"$zig_bin" ar t librelift_screenfx.a >/dev/null
cmp "$root/gpus/screenfx/NOTICE" screenfx-NOTICES.txt
"$zig_bin" cc -target "$zig_target" ${cc_args[@]+"${cc_args[@]}"} -fPIC -g0 -fno-sanitize=all -I "$root/gpus/screenfx/include" \
    -c "$root/scripts/ci/screenfx-package-check.c" -o screenfx-package-check.o
case "$host" in
    android-arm64) linker=("$ndk_bin/aarch64-linux-android26-clang" -shared -Wl,--no-undefined) ;;
    macos-*) linker=(xcrun --sdk macosx clang -arch "${zig_target%%-*}" -isysroot "$sdkroot" -mmacosx-version-min=12.0) ;;
    ios-arm64) linker=(xcrun --sdk iphoneos clang -arch arm64 -isysroot "$sdkroot" -miphoneos-version-min=15.0) ;;
    *) linker=("$zig_bin" c++ -target "$zig_target") ;;
esac
if [[ $host == macos-arm64 ]]; then
    linker=("${linker[@]/aarch64/arm64}")
fi
"${linker[@]}" screenfx-package-check.o librelift_screenfx.a "${link_args[@]}" -o screenfx-package-check
case "$host:$(uname -s):$(uname -m)" in
    linux-x64:Linux:x86_64|linux-arm64:Linux:aarch64|macos-arm64:Darwin:arm64|macos-x64:Darwin:x86_64)
        ./screenfx-package-check ;;
    *) file screenfx-package-check ;;
esac
rm screenfx-package-check.o
