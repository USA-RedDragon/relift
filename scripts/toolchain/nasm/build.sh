set -euo pipefail
host=${1:?expected linux-x64, macos-x64, macos-arm64, macos-universal or windows-x64}
work=${2:?expected a work directory}
out=${3:?expected an output directory}
version=3.01
sha=b7324cbe86e767b65f26f467ed8b12ad80e124e3ccb89076855c98e43a9eddd4
export SOURCE_DATE_EPOCH=1760165045 LC_ALL=C TZ=UTC
name=nasm-$version
mkdir -p "$work" "$out"
work=$(cd "$work" && pwd)
out=$(cd "$out" && pwd)
archive=$work/$name.tar.xz
if [ -n "${NASM_SOURCE_ARCHIVE:-}" ]; then
  cp -- "$NASM_SOURCE_ARCHIVE" "$archive"
else
  curl --disable --fail --silent --show-error --location --proto '=https' --proto-redir '=https' \
    --max-time 150 --output "$archive" "https://www.nasm.us/pub/nasm/releasebuilds/$version/$name.tar.xz"
fi
if command -v sha256sum >/dev/null; then
  printf '%s  %s\n' "$sha" "$archive" | sha256sum -c -
else
  printf '%s  %s\n' "$sha" "$archive" | shasum -a 256 -c -
fi
build_macos() (
  arch=$1
  dir=$work/$arch
  mkdir -p "$dir"
  tar -xJf "$archive" -C "$dir"
  cd "$dir/$name"
  export CC="clang -arch $arch" MACOSX_DEPLOYMENT_TARGET=13.0
  args=(--without-zlib)
  build=$(uname -m)
  target=$arch
  if [ "$build" = arm64 ]; then build=aarch64; fi
  if [ "$target" = arm64 ]; then target=aarch64; fi
  if [ "$build" != "$target" ]; then
    args+=("--build=$build-apple-darwin" "--host=$target-apple-darwin")
  fi
  if [ "$arch" = x86_64 ]; then
    export CFLAGS="${CFLAGS:+$CFLAGS }-march=x86-64"
  fi
  ./configure "${args[@]}"
  make -j2 nasm
  strip -S -x nasm
)
package_macos() {
  slices=()
  for arch in "$@"; do
    build_macos "$arch"
    slices+=("$work/$arch/$name/nasm")
  done
  asset=$out/nasm-$host
  if [ "${#slices[@]}" -eq 1 ]; then
    cp -- "${slices[0]}" "$asset"
  else
    lipo -create "${slices[@]}" -output "$asset"
  fi
  lipo "$asset" -verify_arch "$@"
  lipo "$asset" -info
}
case "$host" in
  macos-x64) package_macos x86_64; exit ;;
  macos-arm64) package_macos arm64; exit ;;
  macos-universal) package_macos x86_64 arm64; exit ;;
esac
tar -xJf "$archive" -C "$work"
cd "$work/$name"
args=(--without-zlib)
export CFLAGS="${CFLAGS:+$CFLAGS }-march=x86-64"
bin=nasm
case "$host" in
  linux-x64)
    test "$(uname -m)" = x86_64
    ;;
  windows-x64)
    export CC=x86_64-w64-mingw32-gcc-posix LDFLAGS=-static
    args+=(--host=x86_64-w64-mingw32)
    bin=nasm.exe
    ;;
  *) exit 2 ;;
esac
./configure "${args[@]}"
make -j2 "$bin"
case "$host" in
  linux-x64)
    ./nasm -v | grep -F "NASM version $version"
    strip --strip-all nasm
    ;;
  windows-x64)
    x86_64-w64-mingw32-objdump -f nasm.exe | grep -F 'pei-x86-64'
    x86_64-w64-mingw32-strip --strip-all nasm.exe
    ;;
esac
cp -- "$bin" "$out/nasm-$host${bin#nasm}"
if [ "$host" = linux-x64 ]; then
  {
    cat LICENSE
    printf '\nBundled zlib\n\n'
    cat zlib/LICENSE
  } > "$out/nasm-LICENSE.txt"
fi
