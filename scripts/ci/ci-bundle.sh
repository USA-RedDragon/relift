set -euo pipefail
mode=$1
dir=$2
shift 2
identity="${GITHUB_SHA:?missing commit} ${dir##*/}"
fail() { echo "CI artifact $dir: $*" >&2; exit 1; }
case $mode in
  pack) ;;
  unpack)
    [ -s "$dir.tar" ] || fail 'missing or empty archive'
    scratch=$(mktemp -d "$dir.XXXXXX")
    trap 'rm -rf "$scratch"' EXIT
    tar -xf "$dir.tar" -C "$scratch"
    [ "$(cat "$scratch/BUILD")" = "$identity" ] || fail 'wrong commit or artifact'
    (cd "$scratch" && sha256sum --check --strict SHA256SUMS)
    [ ! -e "$dir" ] || fail 'destination already exists'
    mv "$scratch" "$dir"
    ;;
  *) fail 'expected pack or unpack' ;;
esac
cd "$dir"
if [ "$#" = 0 ]; then
  shopt -s nullglob
  set -- *.static *.pie
fi
[ "$#" -gt 0 ] || fail 'no programs'
for file in "$@"; do
  [ -f "$file" ] && [ -s "$file" ] && [ -x "$file" ] || fail "missing, empty or non-executable $file"
done
if [ "$mode" = pack ]; then
  printf '%s\n' "$identity" >BUILD
  sha256sum "$@" >SHA256SUMS
  tar -cf "$dir.tar" BUILD SHA256SUMS "$@"
fi
