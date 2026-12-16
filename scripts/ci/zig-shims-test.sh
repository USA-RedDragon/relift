#!/usr/bin/env bash
# zig_shims (lib.sh, called by install-zig.sh on macOS) must leave an ld.lld and an llvm-objcopy
# that run the given zig with its own sub-command and every argument, so a clean Mac works
# without hand-made wrappers. The zig here prints what it was called with.
. "$(dirname "$0")/lib.sh"
work=$(mktemp -d "$CI_WORK/zig-shims-test.XXXXXXXX")
trap 'rm -rf "$work"' EXIT
printf '#!/bin/sh\necho "zig:$*"\n' >"$work/zig"
chmod +x "$work/zig"
zig_shims "$work/shim" "$work/zig"
[ "$("$work/shim/ld.lld" -o 'a b' x.o)" = "zig:ld.lld -o a b x.o" ] || { echo "zig-shims-test: ld.lld shim wrong" >&2; exit 1; }
[ "$("$work/shim/llvm-objcopy" -O binary in out)" = "zig:objcopy -O binary in out" ] || { echo "zig-shims-test: llvm-objcopy shim wrong" >&2; exit 1; }
echo "zig-shims-test: ok"
