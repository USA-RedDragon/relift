#!/usr/bin/env bash
# A failed transfer or a bad digest must never reach tar, even when fetch
# runs under the mirror loop's `if` (which disables Bash's errexit).
. "$(dirname "$0")/lib.sh"
work=$(mktemp -d "$CI_WORK/zig-test.XXXXXXXX")
trap 'rm -rf "$work"' EXIT
export CI_WORK=$work GITHUB_PATH=$work/path
curl() {
  while [ "$1" != -o ]; do shift; done
  printf 'corrupt archive' >"$2"
  echo attempt >>"$CI_WORK/attempts"
  return "$transfer_status"
}
tar() {
  touch "$CI_WORK/extracted"
  return 1
}
export -f curl tar
export transfer_status=28
metadata=$(scripts/ci/install-zig.sh --cache-info)
case "$(uname -s)" in
  Darwin) name=zig-aarch64-macos-$ZIG_VERSION sum=$ZIG_SHA256_AARCH64_MACOS ;;
  Linux) name=zig-x86_64-linux-$ZIG_VERSION sum=$ZIG_SHA256 ;;
esac
grep -Fxq "key=$name-$sum" <<<"$metadata"
grep -Fxq "path=$work/$name.tar.xz" <<<"$metadata"
[ ! -e "$work/attempts" ]
for transfer_status in 0 28; do
  export transfer_status
  : >"$work/attempts"
  if scripts/ci/install-zig.sh >"$work/log" 2>&1; then
    echo 'install-zig accepted a corrupt archive' >&2
    exit 1
  fi
  if [ -e "$work/extracted" ] || compgen -G "$work/*.tar.xz" >/dev/null; then
    echo 'install-zig cached or extracted unverified bytes' >&2
    exit 1
  fi
  [ "$(wc -l <"$work/attempts")" -gt 1 ] || { echo 'no fallback mirror attempted' >&2; exit 1; }
done
