#!/bin/sh
# A miss must fail the test, not select a different adapter and report success.
set -eu
check_miss() {
    if log=$(RELIFT_VIDEO=headless RELIFT_VK_DEVICE=relift-no-such-device "$1" "$2" 2>&1); then
        printf '%s\n' "$log" >&2
        echo "$1 accepted a missing Vulkan device" >&2
        exit 1
    fi
    case $log in
        *'required Vulkan device not found: relift-no-such-device'*) ;;
        *) printf '%s\n' "$log" >&2; exit 1 ;;
    esac
}
check_miss "$1" nvn_color_reduction_preserves_neighboring_colors_on_the_target_and_its_alias
check_miss "$2" vk_instance_and_physical_devices

names=$(RELIFT_VIDEO=headless RELIFT_VK_LIST_DEVICES=1 "$2" 2>/dev/null)
name=$(printf '%s\n' "$names" | LC_ALL=C tr '[:lower:][:upper:]' '[:upper:][:lower:]' | LC_ALL=C awk '/[[:alpha:]]/ { print; exit }')
test -n "$name"
RELIFT_VIDEO=headless RELIFT_VK_DEVICE="$name" "$1" nvn_color_reduction_preserves_neighboring_colors_on_the_target_and_its_alias
RELIFT_VIDEO=headless RELIFT_VK_DEVICE="$name" "$2" vk_instance_and_physical_devices
