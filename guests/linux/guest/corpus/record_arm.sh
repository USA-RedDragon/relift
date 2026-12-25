#!/bin/sh
set -eu
here=$(cd "$(dirname "$0")" && pwd)
out=$(cd "${1:?usage: record_arm.sh OUT_DIR [NAME...]}" && pwd)
shift
qemu=${QEMU_ARM:-qemu-arm}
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
        (cd "$work" && env TMPDIR="$work" $envs "$qemu" -cpu arm11mpcore -L "$sysroot" "$prog" "$@" > "$work/stdout" 2> /dev/null) || code=$?
    else
        (cd "$work" && env TMPDIR="$work" $envs "$qemu" -cpu arm11mpcore "$prog" "$@" > "$work/stdout" 2> /dev/null) || code=$?
    fi
    echo "$code" > "$work/exit"
}
for name in "$@"; do
    dir=$here/$name
    if [ -f "$out/$name.static" ]; then
        prog=$out/$name.static
        run "$name"
        cp "$out/native/$name/stdout" "$dir/expected.arm.stdout"
        cp "$out/native/$name/exit" "$dir/expected.arm.exit"
    fi
    if [ -n "$sysroot" ] && [ -f "$out/$name.dyn" ]; then
        prog=$out/$name.dyn
        run "$name"
        if [ ! -f "$out/$name.static" ]; then
            cp "$out/native/$name/stdout" "$dir/expected.arm.stdout"
            cp "$out/native/$name/exit" "$dir/expected.arm.exit"
        elif ! cmp -s "$out/native/$name/stdout" "$dir/expected.arm.stdout"; then
            cp "$out/native/$name/stdout" "$dir/expected.arm.dyn.stdout"
        else
            rm -f "$dir/expected.arm.dyn.stdout"
        fi
    fi
    rm -rf "$out/native/$name"
done
rmdir "$out/native" 2> /dev/null || true
