#!/usr/bin/env bash
# Build relift for one Rust target inside the pinned rust-cross image, in
# target/cross/TARGET (one folder per target, so local parallel runs do not
# wait on each other), and give the files back to the calling user.
# Usage: cross-image.sh TARGET
. "$(dirname "$0")/lib.sh"

CROSS_IMAGE=ghcr.io/usa-reddragon/rust-cross:1.100.1@sha256:26dea93d797faacc1afc12274176021c59e04c868d6c5d8ea0b183120983f09a
TARGET=${1:?usage: cross-image.sh TARGET}
OWNER="$(id -u):$(id -g)"
CARGO_BUILD_JOBS=${CARGO_BUILD_JOBS:-$(nproc)}
export TARGET OWNER CARGO_BUILD_JOBS

mkdir -p "$ROOT/target/cross/$TARGET"
docker pull -q "$CROSS_IMAGE" >/dev/null
notice=()
if [[ ${2:-} == --ci-link ]]; then
  echo "CI link only: release, opt-level 0, LTO off, 256 codegen units"
  notice=(-e CARGO_PROFILE_RELEASE_LTO=off -e CARGO_PROFILE_RELEASE_OPT_LEVEL=0 -e CARGO_PROFILE_RELEASE_CODEGEN_UNITS=256)
elif [[ ${2:-} == --cli-notices ]]; then
  test -s "$ROOT/target/cli-notices/relift-cli-LICENSE.txt"
  notice=(-e RELIFT_CLI_RUST_NOTICES=/project/target/cli-notices/relift-cli-LICENSE.txt -e RELIFT_CLI_VERSION
    -e RELIFT_RELEASE_C_PREFIX_MAPS=1 -e CARGO_PROFILE_RELEASE_LTO -e CARGO_PROFILE_RELEASE_OPT_LEVEL -e CARGO_PROFILE_RELEASE_CODEGEN_UNITS)
fi
docker run --rm "${notice[@]}" "${DOCKER_CPUS[@]}" -v "$ROOT:/project" -w /project -e TARGET -e OWNER -e CARGO_BUILD_JOBS -e MIRROR_BASE "$CROSS_IMAGE" bash -euo pipefail -c '
  pinned=$(sed -n "s/^channel = \"\(.*\)\"$/\1/p" rust-toolchain.toml)
  test "${RUST_VERSION:?the image must set RUST_VERSION}" = "$pinned" \
    || { echo "error: the image carries Rust $RUST_VERSION but rust-toolchain.toml pins $pinned"; exit 1; }
  export RUSTUP_TOOLCHAIN="$RUST_VERSION"
  rustup target list --installed | grep -qx "$TARGET" \
    || { echo "error: the image no longer ships $TARGET std"; exit 1; }
  trap "chown -R \"\$OWNER\" target/cross" EXIT
  case "$TARGET" in
    x86_64-pc-windows-gnullvm|aarch64-pc-windows-gnullvm)
      prefix=${TARGET%%-*}-w64-mingw32
      key=$(printf "%s" "$TARGET" | tr - _)
      export "CC_$key=$prefix-clang" "CXX_$key=$prefix-clang++" "AR_$key=$prefix-ar"
      ;;
  esac
  CARGO_TARGET_DIR=target/cross/$TARGET scripts/ci/native-release.sh build --locked --release -p relift --target "$TARGET"
  ls -l target/cross/"$TARGET"/"$TARGET"/release/relift*
'
