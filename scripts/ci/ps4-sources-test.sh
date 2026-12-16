#!/usr/bin/env bash
# The GameCube sources runtime/hosts/ps4/build.sh links must hold every rl_gc_* function the
# listed ones call from other GameCube files: a file added to guests/gc and called from a
# listed one (hollywood.c, from machine.c) once left the PS4 link with undefined references.
# Compiles the listed files with the host clang (no PS4 toolchain) and checks their symbols.
. "$(dirname "$0")/lib.sh"
work=$(mktemp -d "$CI_WORK/ps4-sources-test.XXXXXX")
trap 'rm -rf "$work"' EXIT
list=$(grep -o 'runtime/guests/gc/{[^}]*}\.c' runtime/hosts/ps4/build.sh | head -1)
[ -n "$list" ] || { echo "ps4-sources-test: no GameCube source list in runtime/hosts/ps4/build.sh" >&2; exit 1; }
files=()
for f in $(eval "echo $list"); do files+=("$f"); done
for f in runtime/guests/gc/*.c; do
  case " ${files[*]} " in *" $f "*) continue ;; esac
  # Every GameCube file's own definitions, so a call into an unlisted file is told apart from libc.
  clang -std=c11 -D_GNU_SOURCE -DRL_NO_DEBUG_STUB -DRL_BUILDING_RUNTIME -Iruntime/core/include -Iruntime/core \
    -Iruntime/cpus/ppc/include -Iruntime/cpus/ppc -Iruntime/guests/gc -Iruntime/guests/gc/run \
    -Iruntime/guests/gc/run/include -Igpus/flipperc/include -c "$f" -o "$work/other-$(basename "$f").o" 2>/dev/null || true
done
cflags=(-std=c11 -D_GNU_SOURCE -DRL_NO_DEBUG_STUB -DRL_BUILDING_RUNTIME -Iruntime/core/include -Iruntime/core
  -Iruntime/cpus/ppc/include -Iruntime/cpus/ppc -Iruntime/guests/gc -Iruntime/guests/gc/run
  -Iruntime/guests/gc/run/include -Igpus/flipperc/include)
for f in "${files[@]}"; do
  case $f in */run/*) continue ;; esac
  clang "${cflags[@]}" -c "$f" -o "$work/in-$(basename "$f").o"
done
nm -g --defined-only "$work"/in-*.o | awk 'NF == 3 { print $3 }' | sort -u > "$work/defined"
nm -u "$work"/in-*.o | awk '{ print $2 }' | sort -u > "$work/wanted"
nm -g --defined-only "$work"/other-*.o 2>/dev/null | awk 'NF == 3 { print $3 }' | sort -u > "$work/unlisted"
missing=$(comm -13 "$work/defined" "$work/wanted" | comm -12 - "$work/unlisted")
if [ -n "$missing" ]; then
  echo "ps4-sources-test: the PS4 build's GameCube sources call functions only unlisted GameCube files define:" >&2
  echo "$missing" >&2
  exit 1
fi
echo "ps4-sources-test: ok"
