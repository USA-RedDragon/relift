set -euo pipefail
. "$(dirname "$0")/lib.sh"

scratch=$(mktemp -d "${TMPDIR:-/tmp}/rlgbp.XXXXXX")
trap 'rm -rf -- "$scratch"' EXIT
export TMPDIR=$scratch
target=${CARGO_TARGET_DIR:-target}
cli=${GB_CORPUS_RELIFT:-$target/debug/relift}
if [ -z "${GB_CORPUS_RELIFT:-}" ]; then cargo build --locked -p relift; fi
test -x "$cli"
manifest=guests/gb/devices/Cargo.toml
cargo test --locked --release --no-default-features \
  --manifest-path "$manifest" --target-dir "$scratch/devices" --test poweron_default
cargo test --locked --release --no-default-features --features authored-boot-fixture \
  --manifest-path "$manifest" --target-dir "$scratch/devices" --test authored_boot_fixture
cargo build --locked --release --no-default-features --features authored-boot-fixture \
  --manifest-path "$manifest" --target-dir "$scratch/devices"
archive=$scratch/devices/release/librelift_gb_devices.a
python3 -I scripts/ci/check_gb_device_symbols.py "${NM:-nm}" "$archive"
triple=$(rustc -vV | awk '/^host: / {print $2}')
runtime=$scratch/runtime
mkdir -p "$runtime"
tar -C "$ROOT/runtime" --exclude='./build' --exclude='./lib' -cf - . | tar -C "$runtime" -xf -
dest=$runtime/lib/$triple/librelift_gb_devices.a
mkdir -p "$(dirname "$dest")"
ln -s "$archive" "$dest"
python3 -I runtime/guests/gb/devtests/ci_corpus.py --relift "$cli" --runtime-dir "$runtime" \
  --roms "$scratch/roms" --work "$scratch/work" --jobs "${CI_JOBS:-4}" \
  --cases runtime/guests/gb/devtests/ci_poweron_cases.toml
