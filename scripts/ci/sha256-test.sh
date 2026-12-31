#!/usr/bin/env bash
set -euo pipefail
export CI_WORK=$(mktemp -d "${TMPDIR:-$HOME/.cache}/sha256.XXXXXX")
trap 'rm -rf "$CI_WORK"' EXIT
. "$(dirname "$0")/lib.sh"
cd "$CI_WORK"
mkdir empty
if PATH=$PWD/empty ci_sha256 </dev/null 2>error; then exit 1; fi
grep -Fq 'sha256sum or shasum' error
printf 'ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad  archive.a\ne3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855  release notice\n' >expected
count=0
for tool in sha256sum shasum; do
  bin=$(command -v "$tool") || continue
  mkdir "$tool"
  ln -s "$bin" "$tool/$tool"
  printf abc >archive.a
  : >'release notice'
  (
    PATH=$PWD/$tool
    ci_sha256 archive.a 'release notice' >SHA256SUMS
    ci_sha256 --check --strict SHA256SUMS
    printf broken >archive.a
    if ci_sha256 --check --strict SHA256SUMS >/dev/null 2>&1; then exit 1; fi
    printf abc >archive.a
    printf 'malformed\n' >bad
    ci_sha256 archive.a 'release notice' >>bad
    if ci_sha256 --check --strict bad >/dev/null 2>&1; then exit 1; fi
  )
  cmp expected SHA256SUMS
  printf '%s checks passed\n' "$tool"
  count=$((count + 1))
done
((count > 0))
