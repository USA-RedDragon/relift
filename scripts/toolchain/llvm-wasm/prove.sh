#!/usr/bin/env bash
# Compile and link the C that relift writes for a Game Boy program with the
# wasm toolchain, run under Node's WASI.
# Usage: prove.sh TOOLCHAIN_DIR PROVE_DIR OUT_WASM (a host path)
# PROVE_DIR holds runtime/ (relift's runtime), c/ (the lifted C) and
# librelift_gb_devices.a. Prints the seconds each file took.
set -euo pipefail
tc=$(cd "$1" && pwd)
pd=$(cd "$2" && pwd)
out=$3
here=$(cd "$(dirname "$0")" && pwd)
run() { TC=$tc W=$pd node --no-warnings "$here/run.mjs" "$@"; }
cd "$pd"
rm -rf obj && mkdir -p obj
rt=runtime
srcs=()
for s in core/desc.c core/dispatch.c core/crash.c core/finish.c core/thread.c cpus/sm83/sm83.c guests/gb/exact/exact.c \
  host/wasm/channel.c host/wasm/gb.c host/wasm/support.c; do srcs+=("/w/$rt/$s"); done
while IFS= read -r f; do srcs+=("/w/$f"); done < <(cd "$pd" && find c -name '*.c' | sort)
flags=(--target=wasm32-wasip1 -mtail-call -std=gnu11 -O2 -ffp-contract=off -DRL_GB_LIFTED_ONLY
  --sysroot=/tc/sysroot -resource-dir /tc/resource -I/w/c)
for inc in core core/include cpus/sm83 cpus/sm83/include guests/gb guests/gb/exact guests/gb/exact/include; do
  flags+=(-I/w/$rt/$inc)
done
compile() {
  local src=$1 o=$2 t0 t1
  t0=$(date +%s.%N)
  TC=$tc W=$pd node --no-warnings "$here/run.mjs" bin/clang.wasm "${flags[@]}" -c "$src" -o "/w/obj/$o"
  t1=$(date +%s.%N)
  printf '%s %.2fs\n' "${src#/w/}" "$(echo "$t1 - $t0" | bc)"
}
export -f compile
export tc pd here
export flags_str="${flags[*]}"
i=0
objs=()
for s in "${srcs[@]}"; do
  o=$(printf '%03d.o' $i); i=$((i+1))
  echo "$s $o"
done | xargs -P "${JOBS:-8}" -L1 bash -c 'flags=($flags_str); compile "$0" "$1"'
for o in obj/*.o; do objs+=("/w/$o"); done
t0=$(date +%s.%N)
run bin/wasm-ld.wasm -o "/w/linked.wasm" /tc/sysroot/lib/wasm32-wasip1/crt1-command.o "${objs[@]}" \
  /w/librelift_gb_devices.a -L/tc/sysroot/lib/wasm32-wasip1 -lc /tc/resource/lib/wasm32-unknown-wasip1/libclang_rt.builtins.a \
  --gc-sections -z stack-size=1048576
t1=$(date +%s.%N)
printf 'link %.2fs\n' "$(echo "$t1 - $t0" | bc)"
bash "$here/../../stage-runtime-notices.sh" "$(dirname -- "$out")/licenses"
cp linked.wasm "$out"
ls -l "$out"
