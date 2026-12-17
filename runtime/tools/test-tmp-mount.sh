#!/bin/sh
# Run a command with /tmp backed by a new directory beneath TMPDIR.
set -eu
case ${1:-} in
    ro) bind=--ro-bind ;;
    rw) bind=--bind ;;
    *) echo "usage: TMPDIR=/private/dir $0 ro|rw command [args...]" >&2; exit 2 ;;
esac
shift
[ "$#" -gt 0 ] || exit 2
TMPDIR=$(CDPATH= cd -- "${TMPDIR:?set TMPDIR to a private directory outside /tmp}" && pwd -P)
case $TMPDIR in /tmp|/tmp/*) echo 'test-tmp-mount: TMPDIR must be outside /tmp' >&2; exit 2;; esac
export TMPDIR
if [ "$bind" = --bind ]; then
    export RELIFT_TEST_TMP_MOUNT=1
fi
scratch=$(mktemp -d "$TMPDIR/relift-tmp-mount.XXXXXX")
trap 'rm -rf -- "$scratch"' EXIT
if command -v bwrap >/dev/null 2>&1; then
    if [ "$bind" = --bind ]; then
        set -- --unshare-net -- "$@"
    else
        set -- -- "$@"
    fi
    bwrap --die-with-parent --bind / / --dev-bind /dev /dev "$bind" "$scratch" /tmp "$@"
else
    command -v unshare >/dev/null 2>&1 || { echo 'test-tmp-mount: bwrap or unshare is required' >&2; exit 2; }
    if [ "$bind" = --bind ]; then
        set -- --net -- sh -c 'mount --bind "$1" /tmp && shift && exec "$@"' sh "$scratch" "$@"
    else
        set -- -- sh -c 'mount --bind "$1" /tmp && mount -o remount,bind,ro /tmp && shift && exec "$@"' sh "$scratch" "$@"
    fi
    unshare --user --map-root-user --mount "$@"
fi
