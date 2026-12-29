#!/usr/bin/env bash
. "$(dirname "$0")/lib.sh"

sysroot=()
case $(uname -s) in
  Linux)
    clang=$(realpath /usr/bin/clang)
    profdata="$(dirname "$clang")/llvm-profdata"
    ;;
  Darwin)
    clang=$(xcrun --find clang)
    profdata=$(xcrun --find llvm-profdata)
    sdk=$(xcrun --sdk macosx --show-sdk-path)
    if [[ ! -r "$sdk/usr/lib/libSystem.tbd" ]]; then
      printf 'Clang PGO preflight: macOS SDK at %s has no libSystem.tbd\n' "$sdk" >&2
      exit 1
    fi
    sysroot=(-isysroot "$sdk")
    ;;
  *) printf '%s\n' 'Clang PGO preflight: unsupported host' >&2; exit 1 ;;
esac

bin=$(dirname "$clang")
if [[ "$profdata" != "$bin/llvm-profdata" || ! -x "$bin/clang" || ! -x "$profdata" ]]; then
  printf 'Clang PGO preflight: no matching tools at %s and %s\n' "$bin/clang" "$profdata" >&2
  exit 1
fi
s=$(mktemp -d)
trap 'rm -rf -- "$s"' EXIT
printf '%s\n' 'int main(void) { return 0; }' > "$s/probe.c"
"$bin/clang" ${sysroot[@]+"${sysroot[@]}"} -fprofile-instr-generate "$s/probe.c" -o "$s/probe"
LLVM_PROFILE_FILE="$s/probe.profraw" "$s/probe"
"$profdata" merge -o "$s/probe.profdata" "$s/probe.profraw"
test -s "$s/probe.profdata"
if [[ -n ${GITHUB_PATH:-} ]]; then
  printf '%s\n' "$bin" >> "$GITHUB_PATH"
fi
