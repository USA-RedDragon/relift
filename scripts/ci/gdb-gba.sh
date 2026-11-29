#!/usr/bin/env bash
# The GDB server on a Game Boy Advance program, with a real gdb (arm): makes a 1 KiB cart whose code counts r0 and
# stores it to 0x03000000 in a loop, builds it with `relift build --dev` against this runtime (so the breakpoint
# check the emitter places in the lifted code is what stops), attaches gdb to the running program, reads registers
# and memory, stops twice at a pc breakpoint and twice at a write watchpoint, and detaches.
# Usage: gdb-gba.sh [relift binary]   (default target/debug/relift)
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
  if [ -n "${CI:-}" ]; then echo "gdb-gba: failed, no gdb with the arm target"; exit 1; fi
  echo "gdb-gba: skipped, no gdb with the arm target"
  exit 0
fi
work=${GDB_GBA_WORK:-$CI_WORK/gdb-gba}
rm -rf "$work"
mkdir -p "$work/proj"

# Header (entry B 0xC0, a pattern for the logo, title, complement) and the program at 0xC0:
#   mov r0,#0; mov r1,#0x03000000; loop: add r0,r0,#1; str r0,[r1]; b loop
python3 -I - "$work/loop.gba" <<'EOF'
import struct, sys
rom = bytearray(0x400)
rom[0:4] = struct.pack("<I", 0xEA00002E)
for i in range(156):
    rom[4 + i] = (i * 7 + 3) % 256
rom[0xA0:0xA5] = b"GDBGB"
rom[0xAC:0xB0] = b"AGDB"
rom[0xB0:0xB2] = b"01"
rom[0xB2] = 0x96
prog = [0xE3A00000, 0xE3A01403, 0xE2800001, 0xE5810000, 0xEAFFFFFC]
for i, w in enumerate(prog):
    rom[0xC0 + 4 * i:0xC4 + 4 * i] = struct.pack("<I", w)
rom[0xBD] = (-(sum(rom[0xA0:0xBD]) + 0x19)) & 0xFF
open(sys.argv[1], "wb").write(rom)
EOF

(cd "$work/proj" && "$relift" import "$work/loop.gba" --cache-dir "$work/cache" >import.log 2>&1 &&
  "$relift" build --dev --cache-dir "$work/cache" --runtime-dir "$root/runtime" --package.appimage never >build.log 2>&1) ||
  { echo "gdb-gba: building the cart failed:"; cat "$work/proj/import.log" "$work/proj/build.log" 2>/dev/null; exit 1; }
prog=$(sed -n 's/^  output: //p' "$work/proj/build.log")
[ -x "$prog" ] || { echo "gdb-gba: no program in the build log"; exit 1; }

port=$((30000 + $$ % 20000))
RELIFT_DEBUG_GDB=$port "$prog" --headless --frames 600 --no-save >"$work/run.out" 2>"$work/run.err" &
pid=$!
for _ in $(seq 1 200); do
  grep -q 'GDB server on' "$work/run.err" && break
  sleep 0.05
done
"$gdb_bin" -batch -nx -iex "set debuginfod enabled off" -ex "set architecture arm" \
  -ex "target remote 127.0.0.1:$port" -ex 'info threads' -ex 'p/x $pc' -ex 'x/2wx 0x80000c0' \
  -ex 'break *0x80000cc' -ex continue -ex 'p/x $pc' -ex 'p/x $r0' -ex continue -ex 'p/x $r0' -ex 'delete' \
  -ex 'watch *(int *)0x3000000' -ex continue -ex 'p/x $pc' -ex continue -ex 'p/x $pc' -ex 'delete' \
  -ex detach >"$work/gdb.log" 2>&1 || true
rc=0
wait $pid || rc=$?

fail=0
expect() {
  grep -q "$2" "$1" || { echo "gdb-gba: $(basename "$1") lacks: $2"; fail=1; }
}
expect "$work/gdb.log" 'Thread 1 '
expect "$work/gdb.log" '0x80000c0:.0xe3a00000.0xe3a01403'
expect "$work/gdb.log" 'Breakpoint 1, 0x0*80000cc'
expect "$work/gdb.log" '^\$2 = 0x80000cc$'
expect "$work/gdb.log" 'atchpoint 2: \*(int \*)0x3000000'
expect "$work/gdb.log" 'New value'
# The two breakpoint stops are consecutive passes of the loop: r0 went up by one.
a=$(sed -n 's/^\$3 = 0x//p' "$work/gdb.log" | head -1)
b=$(sed -n 's/^\$4 = 0x//p' "$work/gdb.log" | head -1)
[ -n "$a" ] && [ -n "$b" ] && [ $((0x$b)) -eq $((0x$a + 1)) ] || { echo "gdb-gba: r0 at the two stops: '$a' '$b'"; fail=1; }
[ $rc -eq 0 ] || { echo "gdb-gba: the program failed ($rc)"; fail=1; }
[ $fail -eq 0 ] || { cat "$work/gdb.log" "$work/run.err"; exit 1; }
echo "gdb-gba: ok"
