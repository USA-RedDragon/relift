#!/usr/bin/env bash
# The relift crate's tests that tests-relift-e2e.sh does not run: its library,
# binaries and every test target not named e2e*, so a new target
# lands in exactly one of the two. The tests run under macOS's default limit
# of 256 open files on every host, so a test that holds more at once fails
# here too, not only on a Mac.
. "$(dirname "$0")/lib.sh"

# PART 1 or 2 of the hosted job's two halves (every other test target in
# name order; part 1 also runs the unit tests); none runs them all.
part=${1:-all}
case $part in 1 | 2 | all) ;; *) echo "usage: tests-relift.sh [1|2]" >&2; exit 2 ;; esac
args=()
[ "$part" = 2 ] || args+=(--lib)
i=0
list=$(meta_jq '.packages[] | select(.name == "relift") | .targets[] | select(.kind | index("test")) | .name' | LC_ALL=C sort)
while read -r name; do
  # e2e*: tests-relift-e2e.sh; emit_x86*, emit_x64: tests-x86.sh.
  case $name in e2e* | emit_x86* | emit_x64) continue ;; esac
  i=$((i + 1))
  [ "$part" = all ] || [ $(((i - 1) % 2 + 1)) = "$part" ] || continue
  args+=(--test "$name")
done <<<"$list"
if [ "$part" != 2 ]; then
  cargo fetch --locked --manifest-path cpus/rtcode/Cargo.toml
fi
cargo test -p relift --locked --no-run "${args[@]}"
(ulimit -n 256 && cargo test -p relift --locked "${args[@]}")
