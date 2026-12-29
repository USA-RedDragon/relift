#!/usr/bin/env bash
. "$(dirname "$0")/lib.sh"

rev=c0275f4697e412d6dafb19487abd342bbc111eac
archive=$CI_WORK/picasso-$rev.tar.gz
fetch "https://codeload.github.com/devkitPro/picasso/tar.gz/$rev" \
  3e19820f36dec70645c565e707ba723d632d436d11307b875585795973cb656d "$archive" 60 1 >&2
src=$(mktemp -d "$CI_WORK/picasso.XXXXXXXX")
trap 'rm -rf -- "$src"' EXIT
tar -xzf "$archive" --strip-components=1 -C "$src"
"${CXX:-c++}" -O2 -std=c++11 '-DPACKAGE_STRING="picasso 2.7.2"' \
  "$src/source/picasso_frontend.cpp" "$src/source/picasso_assembler.cpp" -o "$src/picasso"
"$src/picasso" --version | grep -F 'picasso 2.7.2' >&2
mv "$src/picasso" "$CI_WORK/picasso-$rev"
printf '%s\n' "$CI_WORK/picasso-$rev"
