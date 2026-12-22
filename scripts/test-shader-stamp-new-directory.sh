#!/usr/bin/env bash
set -euo pipefail

if [[ ${1:-} != --disposable-checkout ]]; then
    printf 'Usage: %s --disposable-checkout\n' "$0" >&2
    exit 2
fi
cd "$(dirname "$0")/.."
backup=$(mktemp -d "$PWD/.shader-stamp-test.XXXXXXXX")
trap 'if [[ -d $backup/r700c ]]; then mv "$backup/r700c" gpus/; fi; rmdir "$backup"' EXIT
mv gpus/r700c "$backup/"

test_stamp() {
    cargo test --locked -p relift --lib \
        switch::shaders::tests::the_stamp_is_the_hash_the_script_computes_for_the_tree -- --exact
}
test_stamp
mv "$backup/r700c" gpus/
test_stamp
