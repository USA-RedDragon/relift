#!/usr/bin/env bash
# Offline integration test with a native launcher and both pinned release stubs.
set -euo pipefail
if [[ $# != 2 ]]; then
    echo 'usage: test_appimage.sh <native-relift-launcher> <runtime-release-dir>' >&2
    exit 2
fi
here=$(cd -- "$(dirname -- "$0")" && pwd)
work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT
case $(uname -m) in
    x86_64) other=aarch64 ;;
    aarch64) other=x86_64 ;;
    *) echo 'Expected a Linux x86_64 or aarch64 host' >&2; exit 2 ;;
esac
if ARCH=$other "$here/appimage.sh" "$1" "$2/runtime-$other" "$work/wrong.AppImage" 2>"$work/error"; then
    echo 'Packaged a launcher for the wrong architecture' >&2
    exit 1
fi
grep -F 'Launcher architecture does not match' "$work/error"
[[ ! -e $work/wrong.AppImage && ! -e $work/wrong.AppImage.NOTICES.txt ]]
ARCH=$(uname -m)
export ARCH
# Link a real version requirement without needing a newer host libc.
printf 'GLIBC_2.40 { global: future; };\n' > "$work/versions"
printf 'void future(void) {}\n' | cc -x c -shared -fPIC -Wl,--version-script="$work/versions" \
    -o "$work/libfuture.so" -
printf 'extern void future(void); int main(void) { future(); }\n' | \
    cc -x c - -L"$work" -lfuture -o "$work/future"
if "$here/appimage.sh" "$work/future" "$2/runtime-$ARCH" "$work/new.AppImage" 2>"$work/error"; then
    echo 'Packaged a launcher requiring glibc newer than Ubuntu 24.04' >&2
    exit 1
fi
grep -F 'GLIBC_2.40 exceeds the launcher baseline GLIBC_2.39' "$work/error"
[[ ! -e $work/new.AppImage && ! -e $work/new.AppImage.NOTICES.txt ]]
"$here/appimage.sh" "$1" "$2/runtime-$ARCH" "$work/native.AppImage"
(cd "$work" && ./native.AppImage --appimage-extract)
cmp "$1" "$work/squashfs-root/AppRun"
cmp "$work/native.AppImage.NOTICES.txt" "$work/squashfs-root/appimage-runtime-NOTICES.txt"
