#!/bin/sh
set -eu
suite=$1
fixture=vk_instance_and_physical_devices
run() {
    env -u RELIFT_VK_DEVICE -u RELIFT_VK_REQUIRE RELIFT_VULKAN_LIBRARY=libvulkan.so.1 \
        VK_DRIVER_FILES=/dev/null VK_ICD_FILENAMES=/dev/null VK_LOADER_LAYERS_DISABLE='*' \
        "$@" sh core/tests/read-only-cwd.sh "$suite" "$fixture" 2>&1
}
check() {
    expected=$1 outcome=$2 summary=$3
    shift 3
    status=0
    output=$(run "$@") || status=$?
    printf '%s\n' "$output"
    test "$status" -eq "$expected"
    printf '%s\n' "$output" | grep -Eq "^${outcome} ${fixture}([[:space:]]|$)"
    printf '%s\n' "$output" | grep -Fx "$summary (filters: $fixture)"
}
check 0 SKIP '1 tests, 0 failed, 1 skipped'
check 1 FAIL '1 tests, 1 failed' RELIFT_VK_REQUIRE=1
