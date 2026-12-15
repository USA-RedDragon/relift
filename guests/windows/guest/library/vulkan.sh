#!/bin/sh
# Stage 2b: an owned DLL records into the host's command buffer.
set -eu
src=$(cd "$(dirname "$0")" && pwd)
mkdir -p "$1"
cd "$1"
glslc --target-env=vulkan1.1 -mfmt=c "$src/fill.comp" -o fill.h
clang --target=x86_64-pc-windows-msvc -O2 -fno-builtin -ffreestanding -I. -idirafter /usr/include -c "$src/vulkan.c" -o vulkan.obj
llvm-dlltool -m i386:x86-64 -d "$src/vulkan.def" -l vulkan.lib
lld-link /dll /nodefaultlib /entry:start /out:vkprobe.dll vulkan.obj vulkan.lib
"$RELIFT" import --as library --abi "$src/vulkan.toml" vkprobe.dll
"$RELIFT" build
cd build/library/vkprobe
grep -q '"vulkan!vkGetDeviceProcAddr"' abi.json
cc -I. -I"$1" -Wall -Werror "$src/vulkan_host.c" libvkprobe.a -pthread -lm -lvulkan -o host
VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation ./host
