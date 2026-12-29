#!/usr/bin/env bash
set -euo pipefail
export RELIFT_CI=1 RUSTUP_AUTO_INSTALL=0 CARGO_PROFILE_DEV_DEBUG=0 CARGO_INCREMENTAL=0
t=$(mktemp -d /tmp/nld.XXXXXX)
trap 'rm -rf -- "$t"' EXIT
export TMPDIR=$t
ex=guests/n64/guest/examples
sha256sum "$ex"/dynamic_ld.{rs,c}
a=$CARGO_TARGET_DIR/release/librelift_gb_devices.a
cargo build --offline --locked --release --no-default-features -j4 --manifest-path guests/gb/devices/Cargo.toml
make -s -C runtime -j4 -W guests/n64/code.c -W guests/n64/run/cpu.c N64_CART_LIB="$a" cross-n64
for op in jr jalr; do
    cargo run --offline --locked -j4 -p relift-n64 --example dynamic_ld -- "$t/$op" "$op"
    clang -std=gnu11 -O2 -fno-lto -Iruntime/core -Iruntime/core/include -Iruntime/cpus/mips -Iruntime/cpus/mips/include -Iruntime/cpus/rsp -Iruntime/cpus/rsp/include -Iruntime/guests/n64/run -Iruntime/guests/n64/run/include -Iruntime/guests/n64 "$ex/dynamic_ld.c" "$t/$op"/*.c -Wl,--start-group runtime/build/host/librelift_{n64_run,n64,mips,rsp,core}.a "$a" -Wl,--end-group -lm -lpthread -ldl -o "$t/ld"
    d=$("$t/ld" "$t/$op/rom.z64" 20)
    i=$("$t/ld" "$t/$op/rom.z64" 40)
    stale=$("$t/ld" "$t/$op/rom.z64" 20 stale)
    printf '%s\n%s\n%s\n' "$d" "$i" "$stale"
    delta=$(( ${d##* } - ${i##* } ))
    echo "LD_CYCLE_DELTA_${op}=$delta"
    test "$delta" = 1
    test "$d" = "$stale"
    gd=$("$t/ld" "$t/$op/rom.z64" 20 guarded)
    gi=$("$t/ld" "$t/$op/rom.z64" 40 guarded)
    printf '%s\n%s\n' "$gd" "$gi"
    guarded=$(( ${gd##* } - ${gi##* } ))
    echo "GUARDED_LD_CYCLE_DELTA_${op}=$guarded"
    test "$guarded" = 1
done
