#!/usr/bin/env bash
# Put LLVM's tools (llvm-mc, llvm-objcopy, ld.lld) on PATH on a hosted macOS
# runner, after Apple's clang: the image's Homebrew LLVM when it has one,
# else Homebrew's llvm and lld. The tests that assemble their programs from
# source need them.
# Usage: macos-llvm.sh
. "$(dirname "$0")/lib.sh"

dirs=()
for f in llvm@18 llvm lld; do
  p=$(brew --prefix "$f" 2>/dev/null)/bin
  [ -d "$p" ] && dirs+=("$p")
done
have() {
  local t d
  for t in llvm-mc llvm-objcopy ld.lld; do
    for d in ${dirs[@]+"${dirs[@]}"}; do
      [ -x "$d/$t" ] && continue 2
    done
    return 1
  done
}
if ! have; then
  brew install llvm lld
  dirs=("$(brew --prefix llvm)/bin" "$(brew --prefix lld)/bin")
  have || { echo "macos-llvm: llvm-mc, llvm-objcopy or ld.lld still missing" >&2; exit 1; }
fi
path=$PATH
for d in ${dirs[@]+"${dirs[@]}"}; do
  path=$path:$d
done
[ -z "${GITHUB_ENV:-}" ] || echo "PATH=$path" >>"$GITHUB_ENV"
printf '%s\n' ${dirs[@]+"${dirs[@]}"}
