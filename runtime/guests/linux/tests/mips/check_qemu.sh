#!/usr/bin/env bash
set -euo pipefail
ulimit -c 0
root=$(cd -- "$(dirname -- "$0")" && pwd)
d=$(mktemp -d "${CI_WORK:-${TMPDIR:-/tmp}}/mips-abi.XXXXXX")
trap 'rm -rf -- "$d"' EXIT
passed=0
for abi in o32 n32 n64; do
    case $abi in
        o32) target=mips; emulator=mips; arch=mips32r2; abiopt=32
             write=4004; fstat=4215; exit_group=4246; exit_call=4001; unknown=4499;;
        n32) target=mips64; emulator=mipsn32; arch=mips64r2; abiopt=n32
             write=6001; fstat=6005; exit_group=6205; exit_call=6058; unknown=6499;;
        n64) target=mips64; emulator=mips64; arch=mips64r2; abiopt=64
             write=5001; fstat=5005; exit_group=5205; exit_call=5058; unknown=5499;;
    esac
    for order in be le; do
        suffix=
        if [ "$order" = le ]; then suffix=el; fi
        image="$d/$abi-$order"
        clang --target="$target$suffix-linux-gnu" -march="$arch" -mabi="$abiopt" \
            -mno-abicalls -fno-pic -fuse-ld=lld -nostdlib -static -Wl,-e,_start \
            -DABI_WRITE="$write" -DABI_FSTAT="$fstat" -DABI_EXIT_GROUP="$exit_group" \
            -DABI_EXIT="$exit_call" -DABI_UNKNOWN="$unknown" "$root/raw_abi.S" -o "$image"
        set +e
        timeout -k 10 10 "qemu-$emulator$suffix" "$image" | tee "$image.out"
        rc=${PIPESTATUS[0]}
        set -e
        printf '%s %s exit=%d\n' "$abi" "$order" "$rc"
        if [ "$rc" = 12 ] && printf 'mips abi\n' | cmp - "$image.out"; then
            passed=$((passed + 1))
        fi
    done
done
printf 'MIPS QEMU ABI fixtures: %d/6 passed\n' "$passed"
test "$passed" -eq 6
