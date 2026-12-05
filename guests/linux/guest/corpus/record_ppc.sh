#!/bin/sh
# Records the expected output of the 32-bit PowerPC corpus builds
# (TARGET=powerpc-linux-musleabihf build.sh) by running them under
# qemu-ppc, whose default CPU is the 750 the lifter targets. The recording
# is a fact about the program, kept as a file; check.sh compares relift's
# run with it and never runs qemu itself. Writes expected.ppc.stdout and
# expected.ppc.exit next to each program's source from the `.static` build,
# or from the `.dyn` build for a program that has only that. A `.dyn` build
# runs through the loader of SYSROOT (a ppc32 musl root: lib/ld-musl-powerpc.so.1
# and lib/libc.so) and, when it prints something else than the static
# build, gets expected.ppc.dyn.stdout.
#
#   record_ppc.sh OUT_DIR [NAME...]
set -eu
here=$(cd "$(dirname "$0")" && pwd)
out=$(cd "${1:?usage: record_ppc.sh OUT_DIR [NAME...]}" && pwd)
shift
qemu=${QEMU_PPC:-qemu-ppc}
sysroot=${SYSROOT:-}
if [ $# -eq 0 ]; then
    set -- $(for d in "$here"/*/; do basename "$d"; done)
fi
run() {
    name=$1
    dir=$here/$name
    work=$out/native/$name
    rm -rf "$work"
    mkdir -p "$work"
    set --
    if [ -f "$dir/args" ]; then
        while IFS= read -r a; do set -- "$@" "$a"; done < "$dir/args"
    fi
    envs=
    [ -f "$dir/env" ] && envs=$(cat "$dir/env")
    code=0
    if [ "$prog" = "$out/$name.dyn" ]; then
        (cd "$work" && env TMPDIR="$work" $envs "$qemu" -L "$sysroot" "$prog" "$@" > "$work/stdout" 2> /dev/null) || code=$?
    else
        (cd "$work" && env TMPDIR="$work" $envs "$qemu" "$prog" "$@" > "$work/stdout" 2> /dev/null) || code=$?
    fi
    echo "$code" > "$work/exit"
}
for name in "$@"; do
    dir=$here/$name
    if [ -f "$out/$name.static" ]; then
        prog=$out/$name.static
        run "$name"
        cp "$out/native/$name/stdout" "$dir/expected.ppc.stdout"
        cp "$out/native/$name/exit" "$dir/expected.ppc.exit"
    fi
    if [ -n "$sysroot" ] && [ -f "$out/$name.dyn" ]; then
        prog=$out/$name.dyn
        run "$name"
        if [ ! -f "$out/$name.static" ]; then
            cp "$out/native/$name/stdout" "$dir/expected.ppc.stdout"
            cp "$out/native/$name/exit" "$dir/expected.ppc.exit"
        elif ! cmp -s "$out/native/$name/stdout" "$dir/expected.ppc.stdout"; then
            cp "$out/native/$name/stdout" "$dir/expected.ppc.dyn.stdout"
        else
            rm -f "$dir/expected.ppc.dyn.stdout"
        fi
    fi
    rm -rf "$out/native/$name"
done
rmdir "$out/native" 2> /dev/null || true
