#!/bin/bash
# Test that the bundled toolchain (build.sh's tree) starts from a copy in another directory, through its own loader
# (RL_TC_LOADER=1, as on a host with an older glibc): clang, clang's own cc1 child, ld.lld, zig, and `zig cc`, which runs
# zig again as a child. The copy leaves out rust/. Usage: test.sh [TREE [SCRATCH_PARENT]]
set -eu
tc=${1:-$HOME/.cache/relift/remote-tc}
parent=${2:-${TMPDIR:-/tmp}}
[ -x "$tc/glibc/ld-linux-x86-64.so.2" ] || { echo "test.sh: $tc has no bundled glibc: run scripts/remote-tc/build.sh $tc" >&2; exit 2; }
copy=$(mktemp -d "$parent/remote-tc-test.XXXXXX")
trap 'rm -rf "$copy"' EXIT
for d in bin glibc lib real; do cp -a --reflink=auto "$tc/$d" "$copy/$d"; done
mkdir "$copy/work"
cd "$copy/work"            # not the tree's directory
export RL_TC_LOADER=1
unset LD_LIBRARY_PATH
printf 'int main(void){return 7;}\n' > a.c
t=$copy
fail() { echo "FAIL: $*" >&2; exit 1; }
"$t/bin/clang" --version | grep -q '^clang version' || fail "clang --version"
"$t/bin/clang" -c a.c -o a.o || fail "clang -c"
"$t/bin/clang" -fno-integrated-cc1 -c a.c -o b.o || fail "clang with its cc1 as a child process"
"$t/bin/ld.lld" --version | grep -q LLD || fail "ld.lld --version"
[ "$("$t/bin/zig" version)" ] || fail "zig version"
"$t/bin/zig" cc -target x86-linux-musl -c a.c -o z.o || fail "zig cc (the re-exec of zig)"
"$t/bin/zig" cc -target x86-linux-musl a.c -o z || fail "zig cc link"
set +e; ./z; rc=$?; set -e
[ "$rc" = 7 ] || fail "the zig-built program returned $rc, not 7"
echo "remote-tc: ok from $copy"
