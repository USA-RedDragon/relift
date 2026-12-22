#!/usr/bin/env bash
# Link the actual cartridge service and dispatcher on both host ABIs.
set -euo pipefail
cd "$(dirname "$0")/../../.."
out=$(mktemp -d)
trap 'rm -rf -- "$out"' EXIT
flags=(-std=gnu11 -O2 -ffunction-sections -fdata-sections -DRL_CARTRIDGE -DRL_NO_DEBUG_STUB -DRL_NO_NATIVE_EXEC -Icore -Icore/include
       core/tests/host/cartridge.c core/desc.c core/dispatch.c core/crash.c core/thread.c core/cartridge/services.c)
cc "${flags[@]}" -Wl,--gc-sections -o "$out/native"
"$out/native"
zig cc -target powerpc-linux-musleabihf -static "${flags[@]}" -Wl,--gc-sections -o "$out/ppc"
qemu-ppc "$out/ppc"
