#!/bin/sh
# Builds run.c with every lowering of guest accesses, in a bundle directory
# (bundle.sh), as run-<variant>:
#   plain      no ordering (RL_X86_MO=0, REP MOVS element by element)
#   rcpc       acquire loads, release stores (LDAPR with FEAT_LRCPC, STLR);
#              stack accesses plain
#   rcpc-all   the same with stack accesses ordered too
#   sc, sc-all sequentially consistent (LDAR, STLR)
#   dmb, dmb-all  plain accesses with DMB ISHLD after loads, DMB ISH before
#              stores
#   str0, str2 rcpc with REP MOVS element by element, plain or ordered
#              (every other variant copies one fenced block)
#
#   CC=clang CFLAGS="-mcpu=apple-m2" sh matrix.sh BUNDLE_DIR
#   (LIBS replaces -lpthread: empty for Android)
set -eu
cd "${1:?usage: matrix.sh BUNDLE_DIR}"
cc=${CC:-clang}
base="-std=c11 -O2 -w -D_GNU_SOURCE -Iinclude ${CFLAGS:-}"
build() {
    name=$1
    shift
    $cc $base "$@" -o "run-$name" run.c kernels.c ${LIBS--lpthread}
}
build plain -DRL_X86_MO=0 -DRL_STR_MODE=0
build rcpc -DRL_X86_MO=1
build rcpc-all -DRL_X86_MO=1 -DRL_X86_MO_ALL
build sc -DRL_X86_MO=2
build sc-all -DRL_X86_MO=2 -DRL_X86_MO_ALL
build dmb -DRL_X86_MO=3
build dmb-all -DRL_X86_MO=3 -DRL_X86_MO_ALL
build str0 -DRL_X86_MO=1 -DRL_STR_MODE=0
build str2 -DRL_X86_MO=1 -DRL_STR_MODE=2
