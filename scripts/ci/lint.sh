#!/usr/bin/env bash
# fmt, clippy, charter, the Android app's game data import logic (with javac),
# generated docs and GPU-API forwarding, deny. The tests run in tests-*.sh.
. "$(dirname "$0")/lib.sh"

scripts/ci/conflict-markers.sh
scripts/ci/ignored-tracked.sh
bash scripts/ci/install-zig-test.sh
bash scripts/ci/sha256-test.sh
bash scripts/ci/lavapipe-fetch-test.sh
bash scripts/ci/apt-sources-test.sh
bash scripts/ci/glx-check-test.sh
bash scripts/ci/meta-jq-test.sh
bash scripts/ci/cpu-test-targets.sh
bash scripts/ci/ps4-sources-test.sh
bash scripts/ci/zig-shims-test.sh
bash scripts/ci/all-lock-test.sh
python3 -I scripts/ci/test_mac_run.py
bash scripts/ci/all-jobs-test.sh
bash scripts/ci/tracked-logs-test.sh
python3 -I runtime/tools/cross/test_apple_sdk.py

cargo fmt --all --check
cargo fmt --manifest-path check/Cargo.toml --all --check
cargo fmt --manifest-path guests/gb/devices/Cargo.toml --all --check
cargo fmt --manifest-path gpus/xlate/Cargo.toml --all --check
cargo fmt --manifest-path gpus/flipperc/Cargo.toml --all --check
cargo fmt --manifest-path check/oracle/rustyboi/Cargo.toml --all --check
cargo fmt --manifest-path cpus/rtcode/Cargo.toml --all --check

cargo clippy --workspace --all-targets --all-features --locked -- -D warnings
cargo clippy --manifest-path check/Cargo.toml --all-targets --all-features --locked -- -D warnings
cargo clippy --manifest-path guests/gb/devices/Cargo.toml --all-targets --all-features --locked -- -D warnings
cargo clippy --manifest-path gpus/xlate/Cargo.toml --all-targets --all-features --locked -- -D warnings
cargo clippy --manifest-path gpus/flipperc/Cargo.toml --all-targets --all-features --locked -- -D warnings
cargo clippy --manifest-path check/oracle/rustyboi/Cargo.toml --all-targets --all-features --locked -- -D warnings
# The run-time code engine library takes exactly one CPU feature.
cargo clippy --manifest-path cpus/rtcode/Cargo.toml --all-targets --locked -- -D warnings
cargo clippy --manifest-path cpus/rtcode/Cargo.toml --all-targets --no-default-features --features x86 --locked -- -D warnings

cargo test -p relift --locked --test menu_font -- --exact shipped_font_matches_pinned_sources
cargo test -p relift --locked --test workspace_charter --test unsafe_roster --test funnels

java_work="$CI_WORK/android-java-tests"
rm -rf "$java_work"
mkdir -p "$java_work/classes" "$java_work/tmp"
javac -Xlint:all -Werror -d "$java_work/classes" \
  relift/src/android/java/GameData.java relift/src/android/test/GameDataTest.java \
  relift/src/android/java/SettingsFile.java relift/src/android/test/SettingsFileTest.java \
  relift/src/android/java/SecondScreenPolicy.java relift/src/android/test/SecondScreenPolicyTest.java
java -Djava.io.tmpdir="$java_work/tmp" -cp "$java_work/classes" dev.relift.app.GameDataTest
java -Djava.io.tmpdir="$java_work/tmp" -cp "$java_work/classes" dev.relift.app.SettingsFileTest
java -Djava.io.tmpdir="$java_work/tmp" -cp "$java_work/classes" dev.relift.app.SecondScreenPolicyTest

version=$(grep -A1 '^name = "configulator-rs"$' Cargo.lock | sed -n 's/^version = "\(.*\)"$/\1/p')
cfg_root="$CI_WORK/configulator-$version"
[ -x "$cfg_root/bin/configulator" ] || cargo install configulator-cli --locked --version "=$version" --root "$cfg_root"
(
  cd relift
  "$cfg_root/bin/configulator" --type Settings --sample --format toml --sample-file ../relift.example.toml --check
)

# Each relift-vkgen configuration against its committed output: the pinned
# registry files (url and sha256 lines, main first, then each extra) are
# fetched and passed in order.
apigen_check() {
  local cfg=$1 out=$2 xml=() url sum
  while read -r url && read -r sum; do
    fetch "$url" "$sum" "$CI_WORK/apigen-$sum.xml"
    xml+=(--xml "$CI_WORK/apigen-$sum.xml")
  done < <(sed -n 's/^\(url\|sha256\) = "\(.*\)"$/\2/p' "$cfg")
  cargo run --locked -q -p relift-gpu-apigen -- "${xml[@]}" --config "$cfg" --out "$out" --check
}
apigen_check gpus/apigen/vkgen.toml runtime/gpuapi/vk/gen
apigen_check gpus/apigen/vk-i386.toml runtime/gpuapi/vk/gen/i386
apigen_check gpus/apigen/vk-win64.toml runtime/gpuapi/vk/gen/win64
apigen_check gpus/apigen/gl.toml runtime/gpuapi/gl/gen/i386
apigen_check gpus/apigen/egl.toml runtime/gpuapi/egl/gen/i386
for arch in x86_64 aarch64; do
  apigen_check gpus/apigen/gl-$arch.toml runtime/gpuapi/gl/gen/$arch
  apigen_check gpus/apigen/egl-$arch.toml runtime/gpuapi/egl/gen/$arch
done

name="cargo-deny-$CARGO_DENY_VERSION-x86_64-unknown-linux-musl"
dir="$CI_WORK/cargo-deny-$CARGO_DENY_VERSION"
fetch "https://github.com/EmbarkStudios/cargo-deny/releases/download/$CARGO_DENY_VERSION/$name.tar.gz" \
  "$CARGO_DENY_SHA256" "$dir/deny.tgz"
[ -x "$dir/$name/cargo-deny" ] || tar -xzf "$dir/deny.tgz" -C "$dir"
"$dir/$name/cargo-deny" check