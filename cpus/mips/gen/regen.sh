#!/bin/sh
set -eu
if [ $# -ne 2 ]; then
    echo "usage: cpus/mips/gen/regen.sh SAIL_LIB MODEL_SRC" >&2
    exit 2
fi
target=${CARGO_TARGET_DIR:-target}
profiles="vr4300 r3000a r5900 allegrex mips32r2 mips64r2"
classes() {
    case $1 in
    vr4300) echo "int ldst branch system cop1" ;;
    r3000a) echo "int ldst branch system cop2" ;;
    r5900) echo "int mmi cop1 cop2 ldst branch system" ;;
    allegrex) echo "int ldst branch system cop1 cop2" ;;
    mips32r2|mips64r2) echo "base" ;;
    esac
}
for p in $profiles; do
    for class in $(classes "$p"); do
        if [ "$p" = vr4300 ]; then
            cp cpus/mips/gen/placeholder.rs "cpus/mips/src/$p/lift/generated/$class.rs"
        else
            sed "s/crate::/crate::$p::/" cpus/mips/gen/placeholder.rs > "cpus/mips/src/$p/lift/generated/$class.rs"
        fi
    done
done
cargo build --locked -q -p relift-cpu-mips-gen
overlays() {
    case $1 in
    r3000a) echo "cpus/mips/gen/r3000a.sail,cpus/mips/gen/gte.sail" ;;
    r5900) echo "cpus/mips/gen/r5900.sail,cpus/mips/gen/r5900-mmi.sail,cpus/mips/gen/r5900-fpu.sail,cpus/mips/gen/vu.sail,cpus/mips/gen/r5900-cop0.sail" ;;
    allegrex) echo "cpus/mips/gen/allegrex.sail,cpus/mips/gen/allegrex-fpu.sail,cpus/mips/gen/vfpu.sail,cpus/mips/gen/vfpu-b.sail" ;;
    mips32r2|mips64r2) echo "cpus/mips/gen/$1.sail,cpus/mips/gen/mipsr2-fpu.sail" ;;
    *) echo "cpus/mips/gen/$1.sail" ;;
    esac
}
for p in $profiles; do
    out=cpus/mips/src/$p/lift/generated
    for f in "decode:cpus/mips/src/$p/decode/generated.rs" $(for c in $(classes "$p"); do printf '%s ' "$c:$out/$c.rs"; done); do
        "$target/debug/relift-cpu-mips-gen" gen "$1" "$2" "$(overlays "$p")" "${f%%:*}" > "${f#*:}.new"
        mv "${f#*:}.new" "${f#*:}"
    done
done
cargo fmt -p relift-cpu-mips