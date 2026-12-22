#!/usr/bin/env bash
# Linux/llvmpipe differential gate. Pass separate prebuilt test dirs (normal,
# optionally -DNVN_SPEC_CHECK). With no arguments, build both from scratch.
set -euo pipefail
ulimit -c 0
here=$(cd "$(dirname "$0")" && pwd)
runtime=$(cd "$here/../../.." && pwd)
scratch=$(mktemp -d "${TMPDIR:-$PWD}/nvn-check.XXXXXXXX")
trap 'rm -rf -- "$scratch"' EXIT
export TMPDIR="$scratch" HOME="$scratch" XDG_CACHE_HOME="$scratch" XDG_DATA_HOME="$scratch"
export VK_DRIVER_FILES=${VK_DRIVER_FILES:-/usr/share/vulkan/icd.d/lvp_icd.json} LP_NUM_THREADS=1
export RELIFT_VIDEO=headless RELIFT_AUDIO=null RELIFT_WARM_THREADS=1 MESA_SHADER_CACHE_DISABLE=true
export PYTHONDONTWRITEBYTECODE=1
if [[ ${1:-} == --static && $# == 1 ]]; then
    set --
elif (( $# == 0 )); then
    set -- "$scratch/normal" "$scratch/forced"
    for dir in "$@"; do
        flags=-g0
        if [[ $dir == "$2" ]]; then flags+=" -DNVN_SPEC_CHECK"; fi
        make -s -j1 -C "$runtime" BUILD="$dir" OPT=-O0 CFLAGS="$flags" "$dir/switch_tests" "$dir/switch_vk_tests" charter
    done
fi
python3 "$here/tools/check_publish.py"
python3 "$here/tools/test_check_publish.py"
python3 "$here/tools/check_spec.py"
python3 "$here/tools/test_check_spec.py"
for dir in "$@"; do
    echo "Differential NVN replay: $dir"
    mode=()
    if [[ $dir != "$1" ]]; then mode+=(--forced); fi
    python3 "$here/tools/differential.py" "$dir" "${mode[@]}" --sync 0
    python3 "$here/tools/differential.py" "$dir" "${mode[@]}" --random --sync 1
done
