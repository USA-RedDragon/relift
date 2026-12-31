#!/usr/bin/env bash
set -euo pipefail

[[ $# -gt 0 ]]
for dir in "$@"; do
    case ${dir##*/} in
        rustlib-rtcode-arm64-linux-x64) cpu=arm64 ;;
        rustlib-rtcode-x86-linux-x64) cpu=x86 ;;
        *) echo "unknown Linux rtcode artifact: $dir" >&2; exit 1 ;;
    esac
    (
        cd "$dir"
        name=librelift_rtcode_ffi.a
        test -s "$name"
        sha256sum --check --strict SHA256SUMS >&2
        digest=$(sha256sum "$name")
        [[ $(<SHA256SUMS) == "$digest" ]]
        component=$(jq -nc --arg archive "$PWD/$name" --arg sha256 "${digest%% *}" --arg cpu "$cpu" \
            '{relift_tag:"dev", target:"x86_64-unknown-linux-gnu", features:[$cpu], archive:$archive, sha256:$sha256}')
        printf 'RELIFT_RTCODE_%s_COMPONENT=%s\n' "${cpu^^}" "$component"
    )
done
