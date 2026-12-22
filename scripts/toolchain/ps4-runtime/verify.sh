#!/usr/bin/env bash
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
source "$here/pinned-zig.sh"
absolutize_path
mkdir "${1:?provide a fresh work directory}"
root=$(cd "$1" && pwd)
mkdir -p "${2:-$root/cache}"
cache=$(cd "${2:-$root/cache}" && pwd)
cd "$root"
export LC_ALL=C TZ=UTC TMPDIR=$root SOURCE_DATE_EPOCH=1762560000
bash "$here/build.sh" first "$cache"
bash "$here/build.sh" independent-rebuild "$cache"
mkdir dist
for file in first/lib/*; do
  cmp "$file" "independent-rebuild/lib/${file##*/}"
  cp "$file" dist/
done
mkdir -p kit/libunwind kit/crt/lib/builtins kit/recipe
cp "$cache/openorbis-musl-$MUSL.tar.gz" kit/
cp first/crt/LICENSE.TXT kit/crt/
(
  cd first
  while read -r sha path; do cp --parents "libunwind/$path" ../kit/; done < "$here/libunwind.sha256"
  cd crt/lib/builtins
  python3 -IB "$here/copy-builtins.py" "$root/kit/crt/lib/builtins"
)
cp "$here"/{*.sh,*.py,*.env,*.sha256,builtins.list,SHA256SUMS,README.md} kit/recipe/
(
  cd kit
  find . -type f -print0 | sort -z | xargs -0 sha256sum > ../dist/SOURCES.sha256
)
tar --sort=name --mtime="@$SOURCE_DATE_EPOCH" --owner=0 --group=0 --numeric-owner \
  --mode='u+rwX,go+rX,go-w' -C kit -cf - . | gzip -n > dist/ps4-runtime-sources.tar.gz
(
  cd dist
  sha256sum -c "$here/SHA256SUMS"
  sha256sum *.a crt1.o *.txt *.tar.gz SOURCES.sha256 > SHA256SUMS
  sha256sum -c SHA256SUMS
)
