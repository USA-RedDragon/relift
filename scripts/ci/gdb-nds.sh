#!/usr/bin/env bash
# The GDB server on a Nintendo DS program, with a real gdb (arm): makes a synthetic cart whose ARM9 counts r0 and
# stores it to 0x02200000 in a loop and whose ARM7 halts itself (the nds formats crate's synth_loop example), builds
# it with `relift build --dev` against this runtime (so the breakpoint check the emitter places in the lifted code is
# what stops), attaches gdb to the running program, reads registers and memory, stops twice at a pc breakpoint and
# twice at a write watchpoint, and detaches. (An ARM7 that hammers main RAM starves the ARM9 in the model, so it halts.)
# Usage: gdb-nds.sh [relift binary]   (default target/debug/relift)
# Skips with exit status 0 when gdb does not know arm, unless CI is set.
. "$(dirname "$0")/lib.sh"
root=$ROOT
relift=${1:-${CARGO_TARGET_DIR:-$root/target}/debug/relift}
relift=$(cd "$(dirname "$relift")" && pwd)/$(basename "$relift")
gdb_bin=${GDB:-}
if [ -z "$gdb_bin" ]; then
  for cand in gdb-multiarch gdb; do
    if command -v "$cand" >/dev/null 2>&1 && "$cand" -batch -nx -ex "set architecture arm" >/dev/null 2>&1; then
      gdb_bin=$cand
      break
    fi
  done
fi
if [ -z "$gdb_bin" ]; then
  if [ -n "${CI:-}" ]; then echo "gdb-nds: failed, no gdb with the arm target"; exit 1; fi
  echo "gdb-nds: skipped, no gdb with the arm target"
  exit 0
fi
work=${GDB_NDS_WORK:-$CI_WORK/gdb-nds}
rm -rf "$work"
mkdir -p "$work/proj"

(cd "$root" && cargo run -q -p relift-nds-formats --example synth_loop -- "$work/loop.nds") ||
  { echo "gdb-nds: making the cart failed"; exit 1; }

(cd "$work/proj" && "$relift" import "$work/loop.nds" --cache-dir "$work/cache" >import.log 2>&1 &&
  "$relift" build --dev --cache-dir "$work/cache" --runtime-dir "$root/runtime" --package.appimage never >build.log 2>&1) ||
  { echo "gdb-nds: building the cart failed:"; cat "$work/proj/import.log" "$work/proj/build.log" 2>/dev/null; exit 1; }
prog=$(sed -n 's/^  output: //p' "$work/proj/build.log")
[ -x "$prog" ] || { echo "gdb-nds: no program in the build log"; exit 1; }

port=$((30000 + $$ % 20000))
RELIFT_DEBUG_GDB=$port "$prog" --headless --frames 600 --no-save >"$work/run.out" 2>"$work/run.err" &
pid=$!
for _ in $(seq 1 200); do
  grep -q 'GDB server on' "$work/run.err" && break
  sleep 0.05
done
"$gdb_bin" -batch -nx -iex "set debuginfod enabled off" -ex "set architecture arm" \
  -ex "target remote 127.0.0.1:$port" -ex 'info threads' -ex 'p/x $pc' -ex 'x/2wx 0x2000400' \
  -ex 'break *0x200040c' -ex continue -ex 'p/x $pc' -ex 'p/x $r0' -ex continue -ex 'p/x $r0' -ex 'delete' \
  -ex 'watch *(int *)0x2200000' -ex continue -ex 'p/x $pc' -ex continue -ex 'p/x $pc' -ex 'delete' \
  -ex detach >"$work/gdb.log" 2>&1 || true
rc=0
wait $pid || rc=$?

fail=0
expect() {
  grep -q "$2" "$1" || { echo "gdb-nds: $(basename "$1") lacks: $2"; fail=1; }
}
expect "$work/gdb.log" 'Thread 1 '
expect "$work/gdb.log" '0x2000400:.0xe3a00000.0xe3a01622'
expect "$work/gdb.log" 'Breakpoint 1, 0x0*200040c'
expect "$work/gdb.log" '^\$2 = 0x200040c$'
expect "$work/gdb.log" 'atchpoint 2: \*(int \*)0x2200000'
expect "$work/gdb.log" 'New value'
# The two breakpoint stops are consecutive passes of the loop: r0 went up by one.
a=$(sed -n 's/^\$3 = 0x//p' "$work/gdb.log" | head -1)
b=$(sed -n 's/^\$4 = 0x//p' "$work/gdb.log" | head -1)
[ -n "$a" ] && [ -n "$b" ] && [ $((0x$b)) -eq $((0x$a + 1)) ] || { echo "gdb-nds: r0 at the two stops: '$a' '$b'"; fail=1; }
[ $rc -eq 0 ] || { echo "gdb-nds: the program failed ($rc)"; fail=1; }
[ $fail -eq 0 ] || { cat "$work/gdb.log" "$work/run.err"; exit 1; }
echo "gdb-nds: ok"
