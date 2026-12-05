#!/usr/bin/env bash
# Build the pinned, patched lavapipe and unpack the pinned Vulkan headers into
# the work dir (the Windows corpus job takes both from this job's artifact, so
# it never builds Mesa itself).
# Usage: windows-lavapipe.sh
. "$(dirname "$0")/lib.sh"

lavapipe_icd
vulkan_include_dir
