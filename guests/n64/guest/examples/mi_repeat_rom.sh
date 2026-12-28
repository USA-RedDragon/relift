#!/usr/bin/env bash
set -euo pipefail
export RELIFT_CI=1 RUSTUP_AUTO_INSTALL=0 CARGO_PROFILE_DEV_DEBUG=0 CARGO_INCREMENTAL=0 RELIFT_VIDEO=headless
src=$PWD
ex=guests/n64/guest/examples
r=$src/runtime
t=$(mktemp -d /tmp/nmi.XXXXXX)
trap 'rm -rf -- "$t"' EXIT
export TMPDIR=$t XDG_CACHE_HOME=$t/cache XDG_DATA_HOME=$t/data XDG_CONFIG_HOME=$t/config
sha256sum "$ex"/mi_repeat_rom.{c,rs} guests/n64/guest/src/program.rs "$r"/guests/n64/machine.c
a=$CARGO_TARGET_DIR/release/librelift_gb_devices.a
cargo build --offline --locked --release --no-default-features -j4 --manifest-path guests/gb/devices/Cargo.toml
make -s -C runtime -j4 -W guests/n64/machine.c -W guests/n64/run/cpu.c N64_CART_LIB="$a" cross-n64
shopt -s globstar
for arm in "$@"; do
  cargo run --offline --locked -j4 -p relift-n64 --example mi_repeat_rom -- "$t" "$arm"
  (
    cd "$t"
    clang -std=gnu11 -O2 -fno-lto -I"$r/core/include" -I"$r/cpus/mips/include" -I"$r/cpus/rsp" -I"$r/cpus/rsp/include" -I"$r/guests/n64/run" -I"$r/guests/n64/run/include" -I"$r/guests/n64" "$src/$ex/mi_repeat_rom.c" c/**/*.c -Wl,--start-group "$r"/build/host/librelift_{n64_run,n64,mips,rsp,core}.a "$a" -Wl,--end-group -lm -lpthread -ldl -o mi
    ./mi --headless --no-audio --frames 3 --no-save --dump mi
    python3 -I - "$arm" <<'PY'
import sys
from pathlib import Path
arm = sys.argv[1]
data = Path('mi.rdram').read_bytes()
observed = data[0x300004:0x300018]
print(f'MI_LIFTED_{arm} {observed.hex()}', flush=True)
assert observed[:4] == bytes.fromhex('12345678'), 'first ordinary store missing'
assert observed[12:16] == bytes.fromhex('12345678'), 'second ordinary store missing'
assert observed[16:20] == bytes(4), 'repeat consumed more than once'
if arm != 'cached':
    assert data[0x300040:0x300044] == bytes(4), 'an annulled slot or failed SC wrote memory'
assert observed[4:12] == bytes.fromhex('12345678' * 2), 'armed uncached store did not fill following bus words'
PY
  )
done
