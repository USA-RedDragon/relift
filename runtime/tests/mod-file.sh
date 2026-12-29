#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
if [ "${1:-}" = --build-windows ]; then
    out=${2:?set an absolute output directory}
    case $out in /*) ;; *) exit 2 ;; esac
    mkdir -p "$out"
    wincc=${WINCC:-x86_64-w64-mingw32-gcc}
    set -- -DRL_STATIC_RUNTIME -Icore/include -Icore -ffunction-sections -fdata-sections -Wl,--gc-sections -static
    "$wincc" "$@" -mcx16 -flto -O2 -Icpus/arm64/include -Icpus/arm64 -Iguests/switch -Igpuapi/vk \
        tests/mod-file-commit.c core/mod_file.c core/mod_save.c core/datacheck.c -lwinpthread -o "$out/commit.exe"
    for variant in ex nt-plain; do
        flags=
        if [ "$variant" = nt-plain ]; then flags=-DTEST_FORCE_NT_PLAIN; fi
        "$wincc" "$@" -include tests/mod-file-win-trace.h -DRL_TEST_RENAME_TRACE -DTEST_STABLE_PARENT \
            -DTEST_STAGE_VISIBILITY $flags tests/mod-file.c core/mod_file.c core/mod_save.c core/datacheck.c \
            -lwinpthread -o "$out/$variant.exe"
    done
    exit
fi
scratch_root=${TMPDIR:-}
if [ -z "$scratch_root" ]; then
    scratch_root="$PWD/build"
    mkdir -p "$scratch_root"
fi
scratch=$(mktemp -d "$scratch_root/mod-file.XXXXXXXX")
trap 'rm -rf -- "$scratch"' EXIT
set -- -Icore/include -Icore tests/mod-file.c core/mod_file.c core/mod_save.c core/datacheck.c \
    -ffunction-sections -fdata-sections -Wl,--gc-sections
run_variant() {
    variant_name=$1
    shift
    rc=0
    "$@" || rc=$?
    printf 'mod-file %s exit=%s\n' "$variant_name" "$rc"
    return "$rc"
}
mkdir "$scratch/commit"
"${CC:-cc}" -D_GNU_SOURCE -mcx16 -Icore/include -Icore -Icpus/arm64/include -Icpus/arm64 -Iguests/switch -Igpuapi/vk \
    -ffunction-sections -fdata-sections -Wl,--gc-sections tests/mod-file-commit.c core/mod_file.c core/mod_save.c \
    core/datacheck.c -pthread -o "$scratch/test"
(cd "$scratch/commit" && run_variant commit "$scratch/test")
for variant in normal overlap recovery swap allocation; do
    flags=
    case $variant in
        overlap) flags='-DTEST_OVERLAP -Wl,--wrap=renameat' ;;
        recovery) flags=-DTEST_RECOVERY ;;
        swap) flags='-DTEST_READ_SWAP -Wl,--wrap=fstat' ;;
        allocation) flags='-DTEST_ALLOC_FAILURE -Wl,--wrap=calloc' ;;
    esac
    mkdir "$scratch/$variant"
    "${CC:-cc}" -Wall -Wextra -Werror -pthread -DTEST_JOURNAL $flags "$@" core/save_journal.c -o "$scratch/test"
    (cd "$scratch/$variant" && run_variant "$variant" "$scratch/test")
done
run_wine_variants() (
    export HOME="$scratch/home" WINEPREFIX="$scratch/wine"
    export XDG_CACHE_HOME="$HOME/.cache" XDG_CONFIG_HOME="$HOME/.config" XDG_DATA_HOME="$HOME/.local/share"
    mkdir "$HOME"
    trap 'wineserver -k 2>/dev/null || :; wineserver -w' EXIT
    wineboot --init
    for variant in ex plain; do
        flags=
        if [ "$variant" = plain ]; then flags=-DRL_TEST_RENAME_PLAIN; fi
        fixture="$WINEPREFIX/drive_c/$variant"
        mkdir "$fixture"
        x86_64-w64-mingw32-gcc "$@" -include tests/mod-file-win-trace.h -DRL_STATIC_RUNTIME \
            -DRL_TEST_RENAME_TRACE -DTEST_STABLE_PARENT -DRL_TEST_SPARSE_WRITE $flags -static -lwinpthread -o "$fixture/test.exe"
        (cd "$fixture" && run_variant "$variant" wine ./test.exe)
    done
)
if [ "${TEST_WINE:-0}" = 1 ]; then
    run_wine_variants "$@"
fi
