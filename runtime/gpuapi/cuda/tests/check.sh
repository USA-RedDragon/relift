#!/bin/sh
set -eu
cd "$(dirname "$0")/../../.."
mkdir -p "$1"
cc -O2 -Wall -Wextra -Werror -std=gnu11 -ffunction-sections -fdata-sections -Icore/include \
    gpuapi/cuda/tests/pack.c gpuapi/cuda/launch.c gpuapi/cuda/registry.c gpuapi/cuda/guest.c core/datacheck.c -Wl,--gc-sections -o "$1/pack"
"$1/pack"