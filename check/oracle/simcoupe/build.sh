#!/bin/sh
set -eu
if [ $# -gt 1 ]; then
    echo "usage: check/oracle/simcoupe/build.sh [cache dir]" >&2
    exit 2
fi
here=$(cd "$(dirname "$0")" && pwd)
cache=${1:-$HOME/.cache/relift/simcoupe-oracle}
commit=1f966036543991c05022ce4f95cfbfbb0014b187
sha256=1844321635db1e4bf2524093b0a62f8c681ce2d27a98a5ca1092038604a77cb8
tarball=$cache/simcoupe-$commit.tar.gz
mkdir -p "$cache/bin"
if [ ! -f "$tarball" ]; then
    curl -fsSL --retry 3 -o "$tarball.part" "https://codeload.github.com/simonowen/simcoupe/tar.gz/$commit"
    mv "$tarball.part" "$tarball"
fi
echo "$sha256  $tarball" | sha256sum -c --quiet -
rm -rf "$cache/src"
mkdir -p "$cache/src" "$cache/build"
tar xzf "$tarball" -C "$cache/src" --strip-components=1
for p in "$here"/patches/*.patch; do
    patch -d "$cache/src" -p1 < "$p"
done
cmake -S "$cache/src" -B "$cache/build" -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_FLAGS=-DFMT_USE_CONSTEVAL=0 >/dev/null
cmake --build "$cache/build" -j "${JOBS:-8}" >/dev/null
cp "$cache/build/simcoupe" "$cache/bin/simcoupe"
echo "$cache/bin/simcoupe"
