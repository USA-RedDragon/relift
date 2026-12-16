#!/usr/bin/env bash
# runtime/hosts/ps4/build.sh must take the GameCube runtime's sources the way the native build does
# (every runtime/guests/gc/*.c, runtime/Makefile), not from a hand-kept list: a file added to
# guests/gc and called from a listed one (hollywood.c, from machine.c) once left the PS4 link with
# undefined references. The only files it may leave out are the ones named here, and the files it
# does take must define every rl_gc_* function the others call.
. "$(dirname "$0")/lib.sh"
build=runtime/hosts/ps4/build.sh
if grep -q 'runtime/guests/gc/{' "$build"; then
  echo "ps4-sources-test: $build lists GameCube sources by hand; take runtime/guests/gc/*.c" >&2
  exit 1
fi
grep -q 'for f in runtime/guests/gc/\*\.c' "$build" || { echo "ps4-sources-test: $build does not glob runtime/guests/gc/*.c" >&2; exit 1; }
left_out=$(sed -n '/for f in runtime\/guests\/gc\/\*\.c/,/^done/p' "$build" | grep -o '\*/[a-z_0-9]*\.c' | tr -d '*/' | sort | tr '\n' ' ')
[ "$left_out" = "gxcopy.c gxvk.c " ] || { echo "ps4-sources-test: $build leaves out '$left_out', want only gxcopy.c gxvk.c (add the reason to the build script and this test)" >&2; exit 1; }
work=$(mktemp -d "$CI_WORK/ps4-sources-test.XXXXXX")
trap 'rm -rf "$work"' EXIT
cflags=(-std=c11 -D_GNU_SOURCE -DRL_NO_DEBUG_STUB -DRL_BUILDING_RUNTIME -Iruntime/core/include -Iruntime/core
  -Iruntime/cpus/ppc/include -Iruntime/cpus/ppc -Iruntime/guests/gc -Iruntime/guests/gc/run
  -Iruntime/guests/gc/run/include -Igpus/flipperc/include)
for f in runtime/guests/gc/*.c; do
  case $f in */gxvk.c | */gxcopy.c) continue ;; esac
  clang "${cflags[@]}" -c "$f" -o "$work/$(basename "$f").o"
done
nm -g --defined-only "$work"/*.o | awk 'NF == 3 { print $3 }' | sort -u > "$work/defined"
nm -u "$work"/*.o | awk '{ print $2 }' | grep '^rl_gc_\|^rl_ios_\|^rl_wii_' | sort -u > "$work/wanted"
missing=$(comm -13 "$work/defined" "$work/wanted")
if [ -n "$missing" ]; then
  echo "ps4-sources-test: GameCube sources call functions no taken file defines:" >&2
  echo "$missing" >&2
  exit 1
fi
echo "ps4-sources-test: ok"
