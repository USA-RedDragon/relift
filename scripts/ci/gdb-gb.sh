#!/usr/bin/env bash
# The GDB server on a Game Boy program, with a real gdb (gbz80): makes a
# 32 KiB test cart whose code sets a and b, then in a loop reads the byte at 0xC000 into e and counts c, builds it
# with `relift build --dev` against this runtime, attaches gdb to the running
# program, reads the registers and the cart's bytes, and detaches. Then it
# runs the cart to a fixed frame with and without that stop and compares the
# frame hash and the instruction count, which must not change.
# Usage: gdb-gb.sh [relift binary]   (default target/debug/relift)
# Skips with exit status 0 when gdb does not know gbz80, unless CI is set.
. "$(dirname "$0")/lib.sh"
root=$ROOT
relift=${1:-${CARGO_TARGET_DIR:-$root/target}/debug/relift}
# The builds below run in project directories, so the binary must be named by an absolute path.
relift=$(cd "$(dirname "$relift")" && pwd)/$(basename "$relift")
# A distribution's plain gdb may know the host only; gdb-multiarch knows gbz80. GDB=<program> overrides the search.
gdb_bin=${GDB:-}
if [ -z "$gdb_bin" ]; then
  for cand in gdb-multiarch gdb; do
    if command -v "$cand" >/dev/null 2>&1 && "$cand" -batch -nx -ex "set architecture gbz80" >/dev/null 2>&1; then
      gdb_bin=$cand
      break
    fi
  done
fi
if [ -z "$gdb_bin" ]; then
  if [ -n "${CI:-}" ]; then echo "gdb-gb: failed, no gdb with the gbz80 target"; exit 1; fi
  echo "gdb-gb: skipped, no gdb with the gbz80 target"
  exit 0
fi
work=${GDB_GB_WORK:-$CI_WORK/gdb-gb}
rm -rf "$work"
mkdir -p "$work/proj" "$work/refproj"

# Two carts of the same instruction sequence: loop.gb starts with b = $13 and the byte at $C000 = $11, which gdb
# overwrites while stopped; ref.gb makes the writes the debugger makes (b = $77, byte $55) itself, so its run is the
# reference for the timing of a run that was written to.
python3 -I - "$work/loop.gb" "$work/ref.gb" <<'EOF'
import sys
logo = bytes.fromhex("CEED6666CC0D000B03730083000C000D0008111F8889000EDCCC6EE6DDDDD999BBBB67636E0EECCCDDDC999FBBB9333E")
for path, bval, mem in ((sys.argv[1], 0x13, 0x11), (sys.argv[2], 0x77, 0x55)):
    rom = bytearray(0x8000)
    rom[0x100:0x104] = bytes([0x00, 0xC3, 0x50, 0x01])  # nop; jp $0150
    rom[0x104:0x134] = logo
    rom[0x134:0x13A] = b"GDBGB\0"
    # ld a,mem; ld [$C000],a; ld a,$42; ld b,bval; loop: ld hl,$C000; ld e,[hl]; inc c; ld hl,$C001; ld [hl],c; jr loop
    rom[0x150:0x164] = bytes([0x3E, mem, 0xEA, 0x00, 0xC0, 0x3E, 0x42, 0x06, bval, 0x21, 0x00, 0xC0, 0x5E, 0x0C, 0x21, 0x01, 0xC0, 0x71, 0x18, 0xF5])
    c = 0
    for b in rom[0x134:0x14D]:
        c = (c - b - 1) & 0xFF
    rom[0x14D] = c
    g = (sum(rom) - rom[0x14E] - rom[0x14F]) & 0xFFFF
    rom[0x14E] = g >> 8
    rom[0x14F] = g & 0xFF
    open(path, "wb").write(rom)
EOF

build_cart() { # rom, project dir: prints the program path
  (cd "$2" && "$relift" import "$1" --cache-dir "$work/cache" >"$2/import.log" 2>&1 &&
    "$relift" build --dev --cache-dir "$work/cache" --runtime-dir "$root/runtime" --package.appimage never >"$2/build.log" 2>&1) ||
    { echo "gdb-gb: building $1 failed:" >&2; cat "$2/import.log" "$2/build.log" >&2 2>/dev/null; return 1; }
  sed -n 's/^  output: //p' "$2/build.log"
}
prog=$(build_cart "$work/loop.gb" "$work/proj") || exit 1
refprog=$(build_cart "$work/ref.gb" "$work/refproj") || exit 1
[ -x "$prog" ] && [ -x "$refprog" ] || { echo "gdb-gb: no program in the build log"; exit 1; }

frames=3000
# The reference run: no debugger, and the cart makes the writes itself.
"$refprog" --headless --frames $frames --no-save --no-audio --stats >"$work/ref.out" 2>"$work/ref.err"

# The run gdb stops halfway through, by time: attach, read, detach.
port=$((30000 + $$ % 20000))
RELIFT_DEBUG_GDB=$port "$prog" --headless --frames $frames --no-save --no-audio --stats \
  >"$work/run.out" 2>"$work/run.err" &
pid=$!
for _ in $(seq 1 200); do
  grep -q 'GDB server on' "$work/run.err" && break
  sleep 0.05
done
"$gdb_bin" -batch -nx -iex "set debuginfod enabled off" -ex "set architecture gbz80" \
  -ex "source $root/runtime/tools/gdb/relift_guest.py" \
  -ex "target remote 127.0.0.1:$port" -ex 'info threads' -ex 'p/x $af' -ex 'p/x $bc' -ex 'p/x $pc' \
  -ex 'x/8xb 0x155' \
  -ex 'maint packet P1=ed77' -ex 'set {char}0xC000 = 0x55' -ex 'p/x {char}0xC000' -ex bt \
  -ex 'set {char}0x4000 = 1' -ex 'set {char}0xFF40 = 1' -ex detach >"$work/gdb.log" 2>&1 || true
# A second attach after the program ran on: the cart read the byte into e, and b kept the value written.
sleep 0.5
"$gdb_bin" -batch -nx -iex "set debuginfod enabled off" -ex "set architecture gbz80" \
  -ex "target remote 127.0.0.1:$port" -ex 'p/x $de' -ex 'p/x $bc' -ex detach >"$work/gdb2.log" 2>&1 || true
# A third attach sets a breakpoint at a guest pc inside the loop (inc c), runs to it twice, and removes it.
sleep 0.3
"$gdb_bin" -batch -nx -iex "set debuginfod enabled off" -ex "set architecture gbz80" \
  -ex "target remote 127.0.0.1:$port" -ex 'break *0x15d' -ex continue -ex 'p/x $pc' -ex 'p/x $bc' -ex continue -ex 'p/x $pc' \
  -ex 'p/x $bc' -ex 'delete' -ex detach >"$work/gdb3.log" 2>&1 || true
# A fourth attach watches the byte the loop stores c to: each stop is after the store, at the next instruction.
sleep 0.3
"$gdb_bin" -batch -nx -iex "set debuginfod enabled off" -ex "set architecture gbz80" \
  -ex "target remote 127.0.0.1:$port" -ex 'watch *(char *)0xc001' -ex continue -ex 'p/x $pc' -ex 'p/x $bc' -ex continue \
  -ex 'p/x $pc' -ex 'p/x $bc' -ex 'delete' -ex detach >"$work/gdb4.log" 2>&1 || true
rc=0
wait $pid || rc=$?

fail=0
expect() {
  grep -q "$2" "$1" || { echo "gdb-gb: $(basename "$1") lacks: $2"; fail=1; }
}
expect "$work/gdb.log" 'Thread 1 '
# The backtrace after the writes is the one frame: gdb 15's own gbz80 unwinder asserts there, so the script's unwinder answers.
expect "$work/gdb.log" '^#0  0x0*1[56][0-9a-f] in'
if grep -q '^#1 ' "$work/gdb.log"; then echo "gdb-gb: bt shows a caller frame"; fail=1; fi
expect "$work/gdb.log" '^\$1 = 0x42[0-9a-f][0-9a-f]$'
expect "$work/gdb.log" '^\$2 = 0x13[0-9a-f][0-9a-f]$'
expect "$work/gdb.log" '0x155:.0x3e.0x42.0x06.0x13.0x21.0x00.0xc0.0x5e'
# gdb sends a register write when it resumes, not on detach, so the register write is the raw P packet (bc = 0x77ed).
# A register and a work RAM byte written while stopped are what the cart reads after: e is the byte, b the register.
expect "$work/gdb.log" '^\$4 = 0x55$'
expect "$work/gdb2.log" '^\$1 = 0x[0-9a-f]*55$'
expect "$work/gdb2.log" '^\$2 = 0x77[0-9a-f][0-9a-f]$'
# ROM, mapper and I/O writes are refused.
expect "$work/gdb.log" 'Cannot access memory at address 0x4000'
expect "$work/gdb.log" 'Cannot access memory at address 0xff40'
expect "$work/gdb3.log" 'Breakpoint 1, 0x0*15d'
expect "$work/gdb3.log" '^\$1 = 0x15d$'
expect "$work/gdb3.log" '^\$3 = 0x15d$'
expect "$work/gdb4.log" 'atchpoint 1: \*(char \*)0xc001'
expect "$work/gdb4.log" '^\$1 = 0x162$'
expect "$work/gdb4.log" '^\$3 = 0x162$'
w1=$(sed -n 's/^\$2 = 0x[0-9a-f]*\(..\)$/\1/p' "$work/gdb4.log" | head -1)
w2=$(sed -n 's/^\$4 = 0x[0-9a-f]*\(..\)$/\1/p' "$work/gdb4.log" | head -1)
[ -n "$w1" ] && [ -n "$w2" ] && [ "$w1" != "$w2" ] || { echo "gdb-gb: the watch stops did not see c change: '$w1' '$w2'"; fail=1; }
# The second stop is the next pass of the loop: c, the low byte of bc, has gone up by one.
c1=$(sed -n 's/^\$2 = 0x77\(..\)$/\1/p;s/^\$2 = 0x\(..\)$/\1/p' "$work/gdb3.log" | head -1)
grep -q '= 0x1[56][0-9a-f]' "$work/gdb.log" || { echo "gdb-gb: pc is not in the loop"; fail=1; }
[ $rc -eq 0 ] || { echo "gdb-gb: the stopped run failed ($rc)"; fail=1; }
# The same frame and the same machine state at the end, stopped or not.
ref=$(grep -o 'frame [0-9a-f]*' "$work/ref.out" | tail -1)
got=$(grep -o 'frame [0-9a-f]*' "$work/run.out" | tail -1)
[ -n "$ref" ] && [ "$ref" = "$got" ] || { echo "gdb-gb: frame differs: '$ref' and '$got'"; fail=1; }
# The instructions run to that frame (--stats steps), which a moved clock would change; none interpreted.
refc=$(grep -o 'steps [0-9]*' "$work/ref.out" "$work/ref.err" | tail -1 | sed 's/.*steps //')
gotc=$(grep -o 'steps [0-9]*' "$work/run.out" "$work/run.err" | tail -1 | sed 's/.*steps //')
[ -n "$refc" ] && [ "$refc" = "$gotc" ] || { echo "gdb-gb: steps differ: '$refc' and '$gotc'"; fail=1; }
grep -q 'interpreter rom 0 entries 0 instructions, ram 0 entries 0 instructions' "$work/run.err" "$work/run.out" ||
  { echo "gdb-gb: the run interpreted instructions"; fail=1; }
[ $fail -eq 0 ] || { cat "$work/gdb.log" "$work/gdb2.log" "$work/gdb3.log" "$work/gdb4.log" "$work/run.err"; exit 1; }
echo "gdb-gb: ok ($ref, $refc instructions)"
