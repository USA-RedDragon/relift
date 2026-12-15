#!/bin/sh
# Stage 2b: an owned DLL records into the host's command buffer, once
# importing vulkan-1.dll and once loading it at run time.
set -eu
src=$(cd "$(dirname "$0")" && pwd)
mkdir -p "$1"
cd "$1"
glslc --target-env=vulkan1.1 -mfmt=c "$src/fill.comp" -o fill.h
llvm-dlltool -m i386:x86-64 -d "$src/vulkan.def" -l vulkan.lib
llvm-dlltool -m i386:x86-64 -d "$src/loader.def" -l loader.lib
for kind in imported dynamic; do
    mkdir -p "$kind"
    (
        cd "$kind"
        flags= libs=../vulkan.lib abi=vulkan.toml
        if [ "$kind" = dynamic ]; then
            flags=-DDYNAMIC libs=../loader.lib abi=vulkan_dynamic.toml
        fi
        clang --target=x86_64-pc-windows-msvc -O2 -fno-builtin -ffreestanding $flags -I.. -idirafter /usr/include \
            -c "$src/vulkan.c" -o vulkan.obj
        lld-link /dll /nodefaultlib /entry:start /out:vkprobe.dll vulkan.obj $libs
        "$RELIFT" import --as library --abi "$src/$abi" vkprobe.dll
        "$RELIFT" build
        cd build/library/vkprobe
        grep -q 'debug report' abi.json
        grep -q 'fence retirement' abi.json
        cc -I. -Wall -Werror "$src/vulkan_mock.c" libvkprobe.a -pthread -lm -o mock
        ./mock
        cc -I. -I"$1" -Wall -Werror "$src/vulkan_host.c" libvkprobe.a -pthread -lm -lvulkan -o host
        VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation ./host
        # A failing Vulkan result is named when the trace is on.
        RELIFT_EMBED_VK_TRACE=1 ./host 2>trace.log >/dev/null
        grep -q 'vkGetPhysicalDeviceImageFormatProperties = -11' trace.log || { echo "no Vulkan failure trace"; exit 1; }
    )
done