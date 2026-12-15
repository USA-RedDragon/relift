#!/bin/sh
set -eu
cd "$(dirname "$0")/../../.."
mkdir -p "$1"
glslangValidator -V --target-env vulkan1.1 --vn add_spv gpuapi/cuda/tests/add.comp -o "$1/add.h"
cc -O2 -std=gnu11 -Wall -Wextra -Werror -ffunction-sections -fdata-sections -Icore/include -I"$1" \
    gpuapi/cuda/tests/gpu.c gpuapi/cuda/launch.c core/datacheck.c -lvulkan -Wl,--gc-sections -o "$1/gpu"
