#!/usr/bin/env bash
# The macOS release build in two jobs (release-cli.yaml): crates compiles
# every crate of relift's release build (its library, so not the fat LTO link
# of the program); relift builds the program on the crates job's target dir.
# Usage: release-mac.sh crates|relift RUST-TARGET
. "$(dirname "$0")/lib.sh"

target=${2:?usage: release-mac.sh crates|relift RUST-TARGET}
export RELIFT_RELEASE_C_PREFIX_MAPS=1
case ${1:-} in
  crates) scripts/ci/native-release.sh build --release --locked -p relift --lib --target "$target" ;;
  relift) scripts/ci/native-release.sh build --release --locked -p relift --target "$target" ;;
  *) echo "usage: release-mac.sh crates|relift RUST-TARGET" >&2; exit 2 ;;
esac
