#!/usr/bin/env bash
# Install the pinned zig (ZIG_VERSION in lib.sh) on a hosted Linux x86-64 or
# macOS arm64 runner and put it on PATH for the later steps of the job.
# Usage: install-zig.sh [--cache-info]
. "$(dirname "$0")/lib.sh" >&2

case "$(uname -s)-$(uname -m)" in
  Linux-x86_64) name=zig-x86_64-linux-$ZIG_VERSION sum=$ZIG_SHA256 ;;
  Darwin-arm64) name=zig-aarch64-macos-$ZIG_VERSION sum=$ZIG_SHA256_AARCH64_MACOS ;;
  *) echo "install-zig: no pinned zig for $(uname -s) $(uname -m)" >&2; exit 1 ;;
esac
if [ "${1:-}" = --cache-info ]; then
  printf 'key=%s-%s\npath=%s/%s.tar.xz\n' "$name" "$sum" "$CI_WORK" "$name"
  exit 0
fi
# Try a different mirror on each failure instead of spending up to 12
# minutes retrying the same slow server. All three share the pinned SHA.
fetched=
for base in https://pkg.hexops.org/zig https://zig.linus.dev/zig "https://ziglang.org/download/$ZIG_VERSION"; do
  if fetch "$base/$name.tar.xz" "$sum" "$CI_WORK/$name.tar.xz" 60 0; then
    fetched=1
    break
  fi
  echo "install-zig: $base failed or was too slow" >&2
done
[ -n "$fetched" ] || { echo "install-zig: no mirror gave zig $ZIG_VERSION" >&2; exit 1; }
rm -rf "$CI_WORK/$name"
tar -xJf "$CI_WORK/$name.tar.xz" -C "$CI_WORK"
[ -z "${GITHUB_PATH:-}" ] || echo "$CI_WORK/$name" >>"$GITHUB_PATH"
# macOS: the shims all.sh and the Mac jobs expect (ld.lld, llvm-objcopy) beside the zig folder.
if [ "$(uname -s)" = Darwin ]; then
  zig_shims "$CI_WORK/shim" "$CI_WORK/$name/zig"
  [ -z "${GITHUB_PATH:-}" ] || echo "$CI_WORK/shim" >>"$GITHUB_PATH"
fi
"$CI_WORK/$name/zig" version
