#!/usr/bin/env bash
set -euo pipefail
work=$(mktemp -d "${RUNNER_TEMP:?}/components.XXXXXX")
trap 'rm -rf -- "$work"' EXIT
export RELIFT_ARCHIVES=$work
mkdir -p "$work/src/runtime/core" "$work/src/runtime/guests/gc"
(
  cd "$work/src"
  touch runtime/core/core.h runtime/guests/gc/gc.h
  long=$(printf 'x%.0s' {1..130})/$(printf 'y%.0s' {1..130})/long.c
  mkdir -p "runtime/${long%/*}"
  printf test > "runtime/$long"
  for name in gnu pax bsd; do
    cmd=(tar --format="$name")
    if [[ $name == bsd ]]; then cmd=(bsdtar --format=pax); fi
    "${cmd[@]}" -cf - runtime | zstd -q -o "../$name.tar.zst"
    ln -s "$long" runtime/link
    "${cmd[@]}" -cf - runtime | zstd -q -o "../$name-link.tar.zst"
    unlink runtime/link
  done
)
RUNNER_TEMP=$work scripts/ci/release-components.sh runtime runtime-gc-v0.0.0 "$work/release"
mv "$work/release/runtime-gc.tar.zst" "$work/release/manifest.json" "$work/release/SHA256SUMS" "$work/"
cargo test --locked --manifest-path launcher/Cargo.toml --lib packaged_runtime_and_long_names -- --ignored
