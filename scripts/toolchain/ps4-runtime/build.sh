#!/usr/bin/env bash
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
source "$here/pinned-zig.sh"
absolutize_path
mkdir "${1:?provide a fresh output directory}"
root=$(cd "$1" && pwd)
mkdir -p "${2:-$root/sources}"
cache=$(cd "${2:-$root/sources}" && pwd)
cd "$root"
export LC_ALL=C TMPDIR=$root
fetch() {
  local url=$1 sha=$2 file=$cache/$3
  mkdir -p "$(dirname "$file")"
  if [[ ! -f $file ]]; then
    (
      part=$(mktemp "$file.part.XXXXXXXX")
      trap 'rm -f -- "$part"' EXIT
      curl --proto '=https' --proto-redir '=https' -fsSL --retry 2 --max-time 120 "$url" -o "$part"
      printf '%s  %s\n' "$sha" "$part" | sha256sum --check --status
      mv -T -- "$part" "$file"
    )
  fi
  printf '%s  %s\n' "$sha" "$file" | sha256sum --check --quiet
}
fetch "$MUSL_URL" "$MUSL_SHA256" "openorbis-musl-$MUSL.tar.gz"
fetch "$LLVM_URL" "$LLVM_SHA256" "$LLVM.tar.xz"
mkdir musl crt libunwind lib
tar -xf "$cache/openorbis-musl-$MUSL.tar.gz" --strip-components=1 -C musl
tar -xf "$cache/$LLVM.tar.xz" --strip-components=2 -C crt \
  "$LLVM/compiler-rt/LICENSE.TXT" "$LLVM/compiler-rt/lib/builtins"
while read -r sha path; do
  fetch "$UNWIND_URL/$path" "$sha" "libunwind-$UNWIND/$path"
  mkdir -p "libunwind/$(dirname "$path")"
  cp "$cache/libunwind-$UNWIND/$path" "libunwind/$path"
done < "$here/libunwind.sha256"
(cd libunwind && sha256sum -c --quiet "$here/libunwind.sha256")
bash "$here/compile.sh" > compile.log 2>&1 || { tail -30 compile.log >&2; exit 1; }
cp musl/lib/{libc.a,crt1.o,libunwind.a,libclang_rt.builtins.a} lib/
cd lib
for archive in *.a; do
  "$root/.zig/zig" ar t "$archive" > "../$archive.members"
done
(cd .. && sha256sum -c --quiet "$here/members.sha256")
for file in *.a crt1.o; do
  if grep -aFq -e "$root" -e "$cache" -e '/home/' -e '/github/workspace/' "$file"; then
    echo "build path leaked into $file" >&2; exit 1
  fi
done
python3 -IB "$here/notices.py" "$root" "$MUSL" "$UNWIND" ps4-runtime-NOTICES.txt
sha256sum -c "$here/SHA256SUMS"
