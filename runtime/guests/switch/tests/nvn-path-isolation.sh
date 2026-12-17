#!/bin/sh
# Poison inherited paths before the Switch test constructors execute.
set -eu
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd -P)
outside=$(mktemp -d "${TMPDIR:-/tmp}/nv.XXXXXX")
outside=$(CDPATH= cd -- "$outside" && pwd -P)
trap 'chmod u+w "$outside"; rmdir -- "$outside"' EXIT
chmod 555 "$outside"
if [ -w "$outside" ]; then
    echo 'nvn-path-isolation: cannot make the caller directory read-only' >&2
    exit 2
fi
export RL_TEST_OUTSIDE="$outside"
export RELIFT_NVN_SHADERS="$outside" RELIFT_NVN_TABLES="$outside"
export RELIFT_SDMC="$outside" RELIFT_PIPELINE_CACHE="$outside"
export RELIFT_NVN_TRACE="$outside:0:1" RELIFT_A2C_TABLE="$outside/a2c" RELIFT_TIR_TABLE="$outside/tir"
sh "$here/../../../core/tests/read-only-cwd.sh" "$1" nvn_scratch_does_not_use_inherited_paths
