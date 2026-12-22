#!/usr/bin/env bash
# Cross-link the GameCube host with a synthetic guest. No console required.
. "$(dirname "$0")/lib.sh"
# docgen:region ps4-deps
openorbis=v0.5.4
opengnm=4b295ca54c82c83acf308d1c646a2dfa9ae57350
psbc=28697f007862427ebec54388ec972ce6e3545912
# docgen:end
host=$ROOT/runtime/hosts/ps4
cache=$CI_WORK/ps4
mkdir -p "$cache"
BUILD=$(mktemp -d "$cache/build.XXXXXXXX")
export BUILD
export OO_PS4_TOOLCHAIN=$BUILD/OpenOrbis/PS4Toolchain OPENGNM=$BUILD/opengnm
fetch "https://github.com/OpenOrbis/OpenOrbis-PS4-Toolchain/releases/download/$openorbis/toolchain-llvm-18.tar.gz" \
  3c7cd5bb593ca74fa1c13fd59f3938dc0fc07985167f7275063019e63abe4526 "$cache/oo.tar.gz"
fetch "https://codeload.github.com/PS4-OpenGNM/opengnm/tar.gz/$opengnm" \
  44ce8910b85febfca1c36b783fa5d5c3387f4182092da6b790c89a742f146cc7 "$cache/opengnm.tar.gz"
fetch "https://codeload.github.com/PS4-OpenGNM/opengnm-psbc/tar.gz/$psbc" \
  45712c395f33399e2e75bbdf15d1f442d2462dc7012e65aba261f5b3d305294b "$cache/psbc.tar.gz"
fetch "https://github.com/KhronosGroup/SPIRV-Headers/archive/$SPIRV_HEADERS_COMMIT.tar.gz" \
  "$SPIRV_HEADERS_SHA256" "$cache/spirv.tar.gz"
sdk_prefix=OpenOrbis/PS4Toolchain
imports=(libkernel.so libSceGnmDriver.so libSceVideoOut.so libScePad.so libSceUserService.so)
tar -xzf "$cache/oo.tar.gz" -C "$BUILD" "$sdk_prefix/include" "$sdk_prefix/link.x" \
  "${imports[@]/#/$sdk_prefix/lib/}"
export PS4_SDK_REFERENCE=$BUILD/sdk-reference
mkdir "$PS4_SDK_REFERENCE"
tar -xzf "$cache/oo.tar.gz" -C "$PS4_SDK_REFERENCE" --strip-components=3 \
  "$sdk_prefix/lib/"{crt1.o,libunwind.a,libc.a,libpthread.a}
export PS4_ZIG_CACHE=${PS4_ZIG_CACHE:-$cache/runtime-zig}
bash scripts/toolchain/ps4-runtime/verify.sh "$BUILD/ps4-runtime" "$cache/runtime-sources"
export PS4_RUNTIME_DIR=$BUILD/ps4-runtime/dist
TMPDIR="$BUILD" python3 -IB "$host/sdk/tests/test_sdk.py"
mkdir "$OPENGNM" "$BUILD/psbc" "$BUILD/SPIRV-Headers"
tar -xzf "$cache/opengnm.tar.gz" -C "$OPENGNM" --strip-components=1 \
  --exclude=driver_generic.c --exclude=hwinit_sequences.h
tar -xzf "$cache/psbc.tar.gz" -C "$BUILD/psbc" --strip-components=1
tar -xzf "$cache/spirv.tar.gz" -C "$BUILD/SPIRV-Headers" --strip-components=1
vk_include=$(vulkan_include_dir)
ln -s "$(dirname "$vk_include")" "$BUILD/Vulkan-Headers"
patch -d "$OPENGNM" -p1 < "$host/texture.patch"
patch -d "$BUILD/psbc" -p1 < "$host/psbc.patch"
cp "$OPENGNM/config.orbis.mak" "$OPENGNM/config.mak"
make -C "$OPENGNM" lib CC=clang AR=llvm-ar \
  CFLAGS="-O2 -std=c11 -DOPENGNM_ORBIS -D_GNU_SOURCE -Iinclude -Isrc -fPIC --target=x86_64-pc-freebsd12-elf -isysroot $OO_PS4_TOOLCHAIN -isystem $OO_PS4_TOOLCHAIN/include"
if ! (cd "$BUILD/psbc" && "$host/build-psbc.sh") > "$BUILD/compiler.log" 2>&1; then
  tail -80 "$BUILD/compiler.log"
  exit 1
fi
python3 -I "$host/shaders.py" "$BUILD" "$BUILD/psbc/opengnm-psbc"
"$host/build.sh"
