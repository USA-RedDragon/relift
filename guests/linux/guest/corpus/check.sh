#!/bin/sh
# Lifts, builds and runs corpus programs with relift and compares what they
# print and return with the recorded expected output.
#
#   check.sh OUT_DIR WORK_DIR [NAME[.VARIANT]...]
#
# OUT_DIR holds the programs build.sh made; WORK_DIR gets one project per
# program. RELIFT names the relift binary. Every program is built and run in
# each mode of RELIFT_CHECK_MODES (default: auto trampoline cold): auto lets the
# build pick direct returns when it proves them safe, trampoline forces
# every return through dispatch (emit.trampoline); cold adds the cold copy
# (emit.cold). The output must be the same in all. Every program needs a
# bit of time to compile, so a name list picks some. A `.dyn` program
# imports with SYSROOT, the arm64 root file system or toolchain sysroot that
# holds its libraries (default: the sysroot of AARCH64_GCC,
# aarch64-linux-gnu-gcc), plus the program's `etc` directory when it has
# one. TARGET=x86-linux-musl checks the i386 builds against expected.i386.*
# (record_i386.sh), TARGET=x86_64-linux-musl the x86-64 builds against
# expected.x86_64.* (record_x64.sh); a `.dyn` build whose libc prints
# something else than musl does has its own expected.x86_64.dyn.stdout.
# RELIFT_CHECK_TIMEOUT (default 120 s) ends a program that hangs: it fails with exit 124. For
# x86-64 SYSROOT is the amd64 root file system the `.dyn` programs load
# their libraries from; TARGET=powerpc-linux-* checks the ppc32 builds
# against expected.ppc.* (record_ppc.sh) and SYSROOT is the ppc32 musl root.
# Exit status 1 when any differs.
set -u
here=$(cd "$(dirname "$0")" && pwd)
out=${1:?usage: check.sh OUT_DIR WORK_DIR [NAME[.VARIANT]...]}
work=${2:?usage: check.sh OUT_DIR WORK_DIR [NAME[.VARIANT]...]}
shift 2
relift=${RELIFT:-relift}
sysroot=${SYSROOT:-$("${AARCH64_GCC:-aarch64-linux-gnu-gcc}" -print-sysroot 2>/dev/null || true)}
mkdir -p "$work"
if [ $# -eq 0 ]; then
    list=$(ls "$out" | grep -E '\.(static|pie|gnu|dyn)$')
else
    list=$*
fi
sfx=
if [ "${TARGET:-}" != "" ] && [ "${TARGET#x86-linux}" != "$TARGET" ]; then
    sfx=.i386
fi
if [ "${TARGET:-}" != "" ] && [ "${TARGET#x86_64-linux}" != "$TARGET" ]; then
    sfx=.x86_64
fi
if [ "${TARGET:-}" != "" ] && [ "${TARGET#powerpc-linux}" != "$TARGET" ]; then
    sfx=.ppc
fi
if [ "${TARGET:-}" != "" ] && [ "${TARGET#arm-linux}" != "$TARGET" ]; then
    sfx=.arm
fi
modes=${RELIFT_CHECK_MODES:-auto trampoline cold}
failed=0
for mode in $modes; do
for b in $list; do
    name=${b%.*}
    dir=$here/$name
    # The folder's name is the project's cache key (~/.cache/relift/projects/<name>): the arch suffix keeps the i386
    # and x86-64 builds of one program, which CI runs at once, out of each other's cache.
    proj=$work/$b$sfx
    tag=$b
    forced=false
    cold=false
    case $mode in
    trampoline) forced=true ;;
    cold) cold=true ;;
    esac
    if [ "$mode" != auto ]; then
        proj=$work/$b$sfx.$mode
        tag="$b ($mode)"
    fi
    mkdir -p "$proj"
    flags=
    case $b in
    *.dyn)
        sys=$sysroot
        if [ -d "$dir/etc" ]; then
            sys=$work/sysroot-$name
            if [ ! -d "$sys" ]; then
                mkdir -p "$sys"
                cp -a "$sysroot/lib" "$sysroot/lib64" "$sys/"
                cp -a "$dir/etc" "$sys/etc"
            fi
        fi
        flags="--sysroot $sys"
        ;;
    esac
    if ! (cd "$proj" && rm -f relift.toml && "$relift" import $flags "$out/$b" >import.log 2>&1 && RELIFT_EMIT_TRAMPOLINE=$forced RELIFT_EMIT_COLD=$cold "$relift" build ${RELIFT_BUILD_FLAGS:-} >build.log 2>&1); then
        echo "FAIL $tag: build (see $proj/build.log)"
        # A work folder is often gone by the time someone reads the
        # failure (CI keeps none, local runs clear it): the end of the
        # logs is the record.
        tail -n 30 "$proj/import.log" "$proj/build.log" 2>/dev/null | sed "s/^/    /"
        failed=1
        continue
    fi
    exe=$(sed -n 's/^  output: //p' "$proj/build.log" | tail -n 1)
    set --
    if [ -f "$dir/args" ]; then
        while IFS= read -r a; do set -- "$@" "$a"; done <"$dir/args"
    fi
    envs=
    [ -f "$dir/env" ] && envs=$(cat "$dir/env")
    tmp=$proj/tmp
    rm -rf "$tmp"
    mkdir -p "$tmp"
    # A program that hangs fails after RELIFT_CHECK_TIMEOUT seconds (default 120; the Go programs and
    # the cold mode get four times that) instead of holding its build slot for ever: exit 124.
    limit=${RELIFT_CHECK_TIMEOUT:-120}
    case $b in go_*) limit=$((limit * 4)) ;; esac
    [ "$mode" = cold ] && limit=$((limit * 2))
    rm -f "$proj/self-written.log"
    (cd "$tmp" && env TMPDIR="$tmp" RELIFT_SELF_WRITE_LOG="$proj/self-written.log" $envs timeout -k 5 "$limit" "$exe" "$@" >"$proj/stdout" 2>"$proj/stderr")
    code=$?
    if [ -s "$proj/self-written.log" ]; then
        # A lifted function wrote its own code: the run stopped there and
        # recorded it, as a dev run does; the next build runs it as code
        # written at run time, and that run is the one compared.
        if [ "$code" != 76 ] || ! grep -q "self-written code" "$proj/stderr"; then
            echo "FAIL $tag: the stop on self-written code exited $code without its report (expected 76)"
            failed=1
            continue
        fi
        if [ ! -f "$dir/self_write" ]; then
            echo "FAIL $tag: a lifted function wrote its own code ($(cat "$proj/self-written.log" | tr '\n' ' '))"
            failed=1
            continue
        fi
        if ! (cd "$proj" && RELIFT_EMIT_TRAMPOLINE=$forced RELIFT_EMIT_COLD=$cold "$relift" build ${RELIFT_BUILD_FLAGS:-} >build2.log 2>&1); then
            echo "FAIL $tag: rebuild (see $proj/build2.log)"
            failed=1
            continue
        fi
        rm -rf "$tmp"
        mkdir -p "$tmp"
        (cd "$tmp" && env TMPDIR="$tmp" $envs timeout -k 5 "$limit" "$exe" "$@" >"$proj/stdout" 2>"$proj/stderr")
        code=$?
    elif [ -f "$dir/self_write" ]; then
        echo "FAIL $tag: the program has a self_write file but no lifted function wrote its own code"
        failed=1
        continue
    fi
    [ "$code" = 124 ] && echo "HANG $tag: no exit after ${limit} s, killed"
    want=$dir/expected$sfx.stdout
    [ "$sfx" = .x86_64 ] && [ "${b##*.}" = dyn ] && [ -f "$dir/expected.x86_64.dyn.stdout" ] && want=$dir/expected.x86_64.dyn.stdout
    [ "$sfx" = .ppc ] && [ "${b##*.}" = dyn ] && [ -f "$dir/expected.ppc.dyn.stdout" ] && want=$dir/expected.ppc.dyn.stdout
    if cmp -s "$proj/stdout" "$want" && [ "$code" = "$(cat "$dir/expected$sfx.exit")" ]; then
        echo "ok   $tag"
    else
        echo "FAIL $tag: exit $code, expected $(cat "$dir/expected$sfx.exit"); diff $proj/stdout $want"
        failed=1
    fi
done
done
exit $failed
