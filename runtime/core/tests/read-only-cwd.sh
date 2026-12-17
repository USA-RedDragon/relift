#!/bin/sh
# Run a suite from an empty, read-only cwd, with a separate writable TMPDIR.
set -eu
case ${1:-} in
    /*) ;;
    *) echo 'read-only-cwd: expected an absolute test binary path' >&2; exit 2 ;;
esac
work=$(mktemp -d "${TMPDIR:-/tmp}/rl.XXXXXX")
work=$(CDPATH= cd -- "$work" && pwd -P)
trap 'chmod u+w "$work/cwd"; rm -rf -- "$work"' EXIT
mkdir -- "$work/cwd"
chmod 555 "$work/cwd"
# Do not add another component to TMPDIR: fixtures may use Unix sockets.
export TMPDIR="$work" RELIFT_REPORT_DIR="$work/reports"
cd -- "$work/cwd"
if [ -w . ]; then
    # chmod does not restrict a privileged caller.
    if command -v bwrap >/dev/null 2>&1; then
        bwrap --die-with-parent --bind / / --dev-bind /dev /dev --ro-bind "$work/cwd" "$work/cwd" -- "$@"
    else
        echo 'read-only-cwd: bwrap is required when chmod cannot deny writes' >&2
        exit 2
    fi
else
    "$@"
fi
