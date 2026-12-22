#!/usr/bin/env bash
# From the repository root, run without access to the private comparison source.
set -euo pipefail
unset PS1_SPU_GATE_SOURCE
check=check/ps1-spu-compat/check.sh
# Simulate a source export even in a checkout with complete history.
git() { echo 'unexpected Git dependency' >&2; return 1; }
export -f git
"$check" build

reject() {
    local expected=$1 output
    shift
    if output=$("$check" "$@" 2>&1); then
        echo "unexpected success: $*" >&2
        exit 1
    elif [[ $? != 2 || $output != *"$expected"* ]]; then
        echo "wrong failure for $*: $output" >&2
        exit 1
    fi
}
for mode in sweep tests game; do
    args=("$mode")
    if [[ $mode == game ]]; then args+=(gate unused unused); fi
    reject 'set PS1_SPU_GATE_SOURCE' "${args[@]}"
    PS1_SPU_GATE_SOURCE=runtime/guests/ps1/spu_voice.c \
        reject 'gate source SHA-256 mismatch' "${args[@]}"
done
# A same-length stream must fail on identity, not just the length check.
python3 -c 'import sys; sys.stdout.buffer.write(bytes(25996))' | \
    PS1_SPU_GATE_SOURCE=- reject 'gate source SHA-256 mismatch' sweep
