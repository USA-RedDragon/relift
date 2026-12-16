#!/usr/bin/env bash
# The pinned Mesa download must fall back to a second host when archive.mesa3d.org
# is unreachable, and a failed download must stop lavapipe_icd before tar, even
# inside the $(...) mesh-kat.sh uses (which runs without errexit).
. "$(dirname "$0")/lib.sh"
work=$(mktemp -d "$CI_WORK/lavapipe-test.XXXXXXXX")
trap 'rm -rf "$work"' EXIT
export CI_WORK=$work
payload='stand-in archive'
sum=$(printf '%s' "$payload" | sha256sum | cut -d' ' -f1)
MESA_SHA256=$sum
MESA_MIRROR_SHA256=$sum
MESON_SHA256=$sum
curl() {
  local out url
  while [ "$#" -gt 0 ]; do
    case $1 in
      -o) out=$2 ;;
      http*) url=$1 ;;
    esac
    shift
  done
  echo "$url" >>"$CI_WORK/urls"
  case $url in
    https://archive.mesa3d.org/*) [ "$reachable" = all ] || return 28 ;;
    *) [ "$reachable" != none ] || return 28 ;;
  esac
  printf '%s' "$payload" >"$out"
}
tar() {
  touch "$CI_WORK/extracted"
  return 1
}
export -f curl tar

reachable=mirror
rc=0
icd=$(lavapipe_icd 2>/dev/null) || rc=$?
[ "$rc" -ne 0 ] || { echo 'lavapipe_icd cannot succeed with a stand-in archive' >&2; exit 1; }
[ -e "$work/extracted" ] || { echo 'no fallback mirror gave the Mesa archive' >&2; exit 1; }
grep -q 'gitlab.freedesktop.org' "$work/urls" || { echo 'the fallback mirror was not tried' >&2; exit 1; }

rm -f "$work/extracted" "$work/urls"
rm -rf "$work"/lavapipe-*
reachable=none
rc=0
icd=$(lavapipe_icd 2>/dev/null) || rc=$?
[ "$rc" -ne 0 ] || { echo 'lavapipe_icd accepted a failed download' >&2; exit 1; }
[ ! -e "$work/extracted" ] || { echo 'lavapipe_icd extracted after a failed download' >&2; exit 1; }
