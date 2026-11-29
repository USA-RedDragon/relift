#!/usr/bin/env bash
# The GDB server on a Nintendo 64 program, with a real gdb (mips): makes a synthetic cart whose boot code counts t1
# and stores it to 0x80100000 in a loop (the n64 formats crate's synth_loop example), builds it with `relift build
# --dev` against this runtime (so the breakpoint check the emitter places in the lifted code is what stops), attaches
# gdb to the running program, reads registers and memory, stops twice at a pc breakpoint and twice at a write
# watchpoint, and detaches.
# Usage: gdb-n64.sh [relift binary]   (default target/debug/relift); GPU_RUN=<wrapper> runs the program through it
# Skips with exit status 0 when gdb does not know mips, unless CI is set.
. "$(dirname "$0")/lib.sh"
root=$ROOT
relift=${1:-${CARGO_TARGET_DIR:-$root/target}/debug/relift}
relift=$(cd "$(dirname "$relift")" && pwd)/$(basename "$relift")
gdb_bin=${GDB:-}
if [ -z "$gdb_bin" ]; then
  for cand in gdb-multiarch gdb; do
    if command -v "$cand" >/dev/null 2>&1 && "$cand" -batch -nx -ex "set architecture mips:4300" >/dev/null 2>&1; then
      gdb_bin=$cand
      break
    fi
  done
fi
if [ -z "$gdb_bin" ]; then
  if [ -n "${CI:-}" ]; then echo "gdb-n64: failed, no gdb with the mips target"; exit 1; fi
  echo "gdb-n64: skipped, no gdb with the mips target"
  exit 0
fi
work=${GDB_N64_WORK:-$CI_WORK/gdb-n64}
rm -rf "$work"
mkdir -p "$work/proj"

(cd "$root" && cargo run -q -p relift-n64-formats --example synth_loop -- "$work/loop.z64") ||
  { echo "gdb-n64: making the cart failed"; exit 1; }

(cd "$work/proj" && "$relift" import "$work/loop.z64" --cache-dir "$work/cache" >import.log 2>&1 &&
  "$relift" build --dev --cache-dir "$work/cache" --runtime-dir "$root/runtime" --package.appimage never >build.log 2>&1) ||
  { echo "gdb-n64: building the cart failed:"; cat "$work/proj/import.log" "$work/proj/build.log" 2>/dev/null; exit 1; }
prog=$(sed -n 's/^  output: //p' "$work/proj/build.log")
[ -x "$prog" ] || { echo "gdb-n64: no program in the build log"; exit 1; }

port=$((30000 + $$ % 20000))
RELIFT_DEBUG_GDB=$port ${GPU_RUN:-} "$prog" --headless --frames 600 --no-save >"$work/run.out" 2>"$work/run.err" &
pid=$!
for _ in $(seq 1 200); do
  grep -q 'GDB server on' "$work/run.err" && break
  sleep 0.05
done
timeout 90 "$gdb_bin" -batch -nx -iex "set debuginfod enabled off" -iex "set endian big" -ex "set architecture mips:4300" \
  -ex "target remote 127.0.0.1:$port" -ex 'info threads' -ex 'p/x $pc' -ex 'x/2wx 0x80000400' \
  -ex 'break *0xffffffff8000040c' -ex continue -ex 'p/x $pc' -ex 'p/x $t1' -ex continue -ex 'p/x $t1' -ex 'delete' \
  -ex 'watch *(int *)0xffffffff80100000' -ex continue -ex 'p/x $pc' -ex continue -ex 'p/x $pc' -ex 'delete' \
  -ex detach >"$work/gdb.log" 2>&1 || true
rc=0
wait $pid || rc=$?

fail=0
expect() {
  grep -q "$2" "$1" || { echo "gdb-n64: $(basename "$1") lacks: $2"; fail=1; }
}
expect "$work/gdb.log" 'Thread 1 '
expect "$work/gdb.log" '0x80000400:.0x3c088010.0x24090000'
expect "$work/gdb.log" 'Breakpoint 1, 0x0*8000040c'
expect "$work/gdb.log" '^\$2 = 0x8000040c$'
expect "$work/gdb.log" 'atchpoint 2: \*(int \*)0xffffffff80100000'
expect "$work/gdb.log" 'New value'
# The two breakpoint stops are consecutive passes of the loop: t1 went up by one.
a=$(sed -n 's/^\$3 = 0x//p' "$work/gdb.log" | head -1)
b=$(sed -n 's/^\$4 = 0x//p' "$work/gdb.log" | head -1)
[ -n "$a" ] && [ -n "$b" ] && [ $((0x$b)) -eq $((0x$a + 1)) ] || { echo "gdb-n64: t1 at the two stops: '$a' '$b'"; fail=1; }
[ $rc -eq 0 ] || { echo "gdb-n64: the program failed ($rc)"; fail=1; }
[ $fail -eq 0 ] || { cat "$work/gdb.log" "$work/run.err"; exit 1; }
echo "gdb-n64: ok"
