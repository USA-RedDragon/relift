#!/bin/sh
# A stand-in caller home makes regressions observable without risking the user's cache.
set -eu
[ "$(uname -s)" = Linux ] || exit 0
work=$(mktemp -d "${TMPDIR:-$(dirname -- "$1")}/relift-cache-isolation.XXXXXX")
trap 'rm -rf -- "$work"' EXIT
work=$(CDPATH= cd -- "$work" && pwd -P)
mkdir -- "$work/home" "$work/tmp" "$work/cwd"
status=0
(
    cd -- "$work/cwd"
    unset XDG_DATA_HOME
    HOME="$work/home" TMPDIR="$work/tmp" "$1" driver_cache_
) || status=$?
if ! rmdir -- "$work/home"; then
    echo 'driver-cache isolation: core tests wrote to the caller home' >&2
    exit 1
fi
exit "$status"
