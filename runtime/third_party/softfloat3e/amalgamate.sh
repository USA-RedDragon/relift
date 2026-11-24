#!/bin/sh
# Builds softfloat.c and softfloat.h, the one-file form of Berkeley SoftFloat
# Release 3e (BSD-3-Clause, COPYING.txt) the IA-32 runtime vendors, from a
# checkout of https://github.com/ucb-bar/berkeley-softfloat-3: every object
# of build/template-FAST_INT64/Makefile with the 8086-SSE specialization
# (x86's NaN rules), the 16-bit format left out.
#
#     runtime/third_party/softfloat3e/amalgamate.sh CHECKOUT
set -eu
if [ $# -ne 1 ]; then
    echo "usage: runtime/third_party/softfloat3e/amalgamate.sh CHECKOUT" >&2
    exit 2
fi
src=$1/source
out=$(dirname "$0")
objs=$(sed -n 's/^  \([A-Za-z0-9_]*\)\$(OBJ) \\$/\1/p; s/^  \([A-Za-z0-9_]*\)\$(OBJ)$/\1/p' \
    "$1/build/template-FAST_INT64/Makefile" | grep -v -E 'f16|F16|bf16|BF16|M_|M$|ExtF80M|^extF80M|f128M|F128M'; printf "%s\n" s_mul128To256M s_add256M s_sub256M s_shiftRightJam256M)
{
    echo "/* Berkeley SoftFloat Release 3e, one file (amalgamate.sh from"
    echo " * $(git -C "$1" rev-parse HEAD)); BSD-3-Clause, see COPYING.txt. */"
    echo "#define SOFTFLOAT_FAST_INT64 1"
    echo "#define SOFTFLOAT_ROUND_ODD 1"
    echo "#define SOFTFLOAT_FAST_DIV32TO16 1"
    echo "#define SOFTFLOAT_FAST_DIV64TO32 1"
    echo "#define LITTLEENDIAN 1"
    echo "#define INLINE inline"
    echo "#define THREAD_LOCAL _Thread_local"
    echo "#include <stdbool.h>"
    echo "#include <stdint.h>"
    for h in include/primitiveTypes.h include/softfloat_types.h include/primitives.h \
        8086-SSE/specialize.h include/internals.h include/softfloat.h; do
        sed -e '/#include "/d' "$src/$h"
    done
    for o in $objs; do
        f=$src/$o.c
        [ -f "$f" ] || f=$src/8086-SSE/$o.c
        [ -f "$f" ] || continue
        # f64_to_i64_r_minMag and f128_to_i64_r_minMag test exactness by
        # comparing the signed absZ (sig >> shiftDist, never negative) with
        # the unsigned significand: the same test on the unsigned value
        # keeps the runtime's -Wsign-compare clean.
        sed -e '/#include "/d' -e '/#include <stdbool.h>/d' -e '/#include <stdint.h>/d' \
            -e 's/(absZ<<shiftDist != sig)/(sig>>shiftDist<<shiftDist != sig)/' \
            -e 's/(absZ<<shiftDist != sig64)/(sig64>>shiftDist<<shiftDist != sig64)/' "$f"
    done
} > "$out/softfloat.c"
cp "$1/COPYING.txt" "$out/COPYING.txt"
