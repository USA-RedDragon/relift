#!/usr/bin/env bash
# fetch and fetch_any: ordered sources, one pinned hash, a bad source never wins.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
export CI_WORK=$(mktemp -d "${TMPDIR:-$HOME/.cache}/fetch.XXXXXX")
trap 'rm -rf "$CI_WORK"' EXIT
. "$here/lib.sh"
fail() { echo "FAIL: $*" >&2; exit 1; }
w=$CI_WORK/src; mkdir -p "$w"
printf good > "$w/good"; printf evil > "$w/evil"
sum=$(sha256sum "$w/good" | cut -d' ' -f1)
f=file://$w

fetch_any "$sum" "$CI_WORK/o1" "$f/missing" "$f/evil" "$f/good" 2>/dev/null || fail "third source should serve"
[ "$(cat "$CI_WORK/o1")" = good ] || fail "wrong bytes accepted"
fetch_any "$sum" "$CI_WORK/o2" "$f/missing" "$f/evil" 2>/dev/null && fail "no source matches, must fail"
[ ! -e "$CI_WORK/o2" ] && ! compgen -G "$CI_WORK/o2.part*" || fail "a failed fetch left a file"
mkdir "$w/mirror"; cp "$w/good" "$w/mirror/$sum"
CI_MIRROR_BASE=$f/mirror fetch "$f/missing" "$sum" "$CI_WORK/o3" 1 0 2>/dev/null || fail "mirror by hash should serve"
[ "$(cat "$CI_WORK/o3")" = good ] || fail "mirror bytes"
printf evil > "$w/mirror/$sum"
CI_MIRROR_BASE=$f/mirror fetch "$f/missing" "$sum" "$CI_WORK/o4" 1 0 2>/dev/null && fail "a lying mirror must not win"
python3 -I "$here/test_fetch.py"
echo "fetch-test: ok"
