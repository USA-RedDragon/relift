#!/usr/bin/env bash
# The GDB server on an arm64 Linux program, with a real gdb (aarch64): compiles a small static program whose main
# calls bump() in a loop (zig cc, aarch64-linux-musl), builds it with `relift build --dev` against this runtime,
# attaches gdb to the running program, stops twice at the entry of bump (a pc breakpoint) and twice on a write to
# the global it counts in (a write watchpoint), reads the thread list and registers, and detaches.
# Usage: gdb-linux.sh [relift binary]   (default target/debug/relift)
# Skips with exit status 0 when gdb does not know aarch64 or zig is missing, unless CI is set.
. "$(dirname "$0")/lib.sh"
root=$ROOT
relift=${1:-${CARGO_TARGET_DIR:-$root/target}/debug/relift}
relift=$(cd "$(dirname "$relift")" && pwd)/$(basename "$relift")
gdb_bin=${GDB:-}
if [ -z "$gdb_bin" ]; then
  for cand in gdb-multiarch gdb; do
    if command -v "$cand" >/dev/null 2>&1 && "$cand" -batch -nx -ex "set architecture aarch64" >/dev/null 2>&1; then
      gdb_bin=$cand
      break
    fi
  done
fi
if [ -z "$gdb_bin" ] || ! command -v zig >/dev/null 2>&1; then
  if [ -n "${CI:-}" ]; then echo "gdb-linux: failed, no gdb with the aarch64 target or no zig"; exit 1; fi
  echo "gdb-linux: skipped, no gdb with the aarch64 target or no zig"
  exit 0
fi
work=${GDB_LINUX_WORK:-$CI_WORK/gdb-linux}
rm -rf "$work"
mkdir -p "$work/proj"
cat >"$work/loop.c" <<'EOT'
volatile unsigned counter;
__attribute__((noinline)) void bump(void) { counter++; }
int main(void)
{
    for (unsigned i = 0; i < 400000000u; i++)
        bump();
    return 0;
}
EOT
zig cc -target aarch64-linux-musl -static -O1 -o "$work/loop" "$work/loop.c" || { echo "gdb-linux: compiling failed"; exit 1; }
bump=$(nm "$work/loop" | sed -n 's/^0*\([0-9a-f]*\) T bump$/\1/p')
counter=$(nm "$work/loop" | sed -n 's/^0*\([0-9a-f]*\) B counter$/\1/p')
[ -n "$bump" ] && [ -n "$counter" ] || { echo "gdb-linux: no symbols for bump and counter"; exit 1; }

(cd "$work/proj" && "$relift" import "$work/loop" --cache-dir "$work/cache" >import.log 2>&1 &&
  "$relift" build --dev --cache-dir "$work/cache" --runtime-dir "$root/runtime" --package.appimage never >build.log 2>&1) ||
  { echo "gdb-linux: building the program failed:"; cat "$work/proj/import.log" "$work/proj/build.log" 2>/dev/null; exit 1; }
prog=$(sed -n 's/^  output: //p' "$work/proj/build.log")
[ -x "$prog" ] || { echo "gdb-linux: no program in the build log"; exit 1; }

port=$((30000 + $$ % 20000))
RELIFT_DEBUG_GDB=$port "$prog" >"$work/run.out" 2>"$work/run.err" &
pid=$!
for _ in $(seq 1 200); do
  grep -q 'GDB server on' "$work/run.err" && break
  sleep 0.05
done
timeout 90 "$gdb_bin" -batch -nx -iex "set debuginfod enabled off" -ex "set architecture aarch64" \
  -ex "target remote 127.0.0.1:$port" -ex 'info threads' -ex 'p/x $pc' \
  -ex "break *0x$bump" -ex continue -ex 'p/x $pc' -ex continue -ex 'p/x $pc' -ex 'delete' \
  -ex "watch *(int *)0x$counter" -ex continue -ex 'p/x $pc' -ex continue -ex 'delete' -ex detach >"$work/gdb.log" 2>&1 || true
kill "$pid" 2>/dev/null
wait "$pid" 2>/dev/null || true

fail=0
expect() {
  grep -q "$2" "$1" || { echo "gdb-linux: $(basename "$1") lacks: $2"; fail=1; }
}
expect "$work/gdb.log" 'Thread [0-9]'
expect "$work/gdb.log" "Breakpoint 1, 0x0*$bump"
expect "$work/gdb.log" "^\\\$2 = 0x$bump\$"
expect "$work/gdb.log" "^\\\$3 = 0x$bump\$"
expect "$work/gdb.log" 'atchpoint 2: '
expect "$work/gdb.log" 'New value'
[ $fail -eq 0 ] || { cat "$work/gdb.log" "$work/run.err"; exit 1; }
echo "gdb-linux: ok"
