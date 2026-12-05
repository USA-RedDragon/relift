#!/bin/sh
# Records the expected output of the x86-64 corpus builds by running them
# natively: this PC runs x86-64 programs, so the native run is the oracle.
# Writes expected.x86_64.stdout and expected.x86_64.exit next to each
# program's source from the `.static` (musl) build, or from the `.dyn` build
# for a program that has only that. A `.dyn` build is run through the amd64
# sysroot's loader (SYSROOT) and, when it prints something else than the
# static build, gets expected.x86_64.dyn.stdout.
#
#   record_x64.sh OUT_DIR [NAME...]
set -eu
here=$(cd "$(dirname "$0")" && pwd)
out=${1:?usage: record_x64.sh OUT_DIR [NAME...]}
shift
if [ $# -eq 0 ]; then
    set -- $(for d in "$here"/*/; do basename "$d"; done)
fi
sysroot=${SYSROOT:-}
run() {
    name=$1
    shift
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
        (cd "$work" && env TMPDIR="$work" $envs "$sysroot/lib64/ld-linux-x86-64.so.2" --library-path "$sysroot/usr/lib/x86_64-linux-gnu:$out" "$prog" "$@" > "$work/stdout" 2> /dev/null) || code=$?
    else
        (cd "$work" && env TMPDIR="$work" $envs "$prog" "$@" > "$work/stdout" 2> /dev/null) || code=$?
    fi
    echo "$code" > "$work/exit"
}
for name in "$@"; do
    dir=$here/$name
    if [ -f "$out/$name.static" ]; then
        prog=$out/$name.static
        run "$name"
        cp "$out/native/$name/stdout" "$dir/expected.x86_64.stdout"
        cp "$out/native/$name/exit" "$dir/expected.x86_64.exit"
    fi
    if [ -n "$sysroot" ] && [ -f "$out/$name.dyn" ]; then
        prog=$out/$name.dyn
        run "$name"
        if [ ! -f "$out/$name.static" ]; then
            cp "$out/native/$name/stdout" "$dir/expected.x86_64.stdout"
            cp "$out/native/$name/exit" "$dir/expected.x86_64.exit"
        elif ! cmp -s "$out/native/$name/stdout" "$dir/expected.x86_64.stdout"; then
            cp "$out/native/$name/stdout" "$dir/expected.x86_64.dyn.stdout"
        else
            rm -f "$dir/expected.x86_64.dyn.stdout"
        fi
    fi
    rm -rf "$out/native/$name"
done
