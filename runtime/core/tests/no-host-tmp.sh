#!/bin/sh
# Run a test with a read-only /tmp. Fail even when it ignores a denied write.
set -eu
[ "$#" -gt 0 ] || { echo "usage: TMPDIR=/private/dir $0 test-binary [args...]" >&2; exit 2; }
command -v strace >/dev/null 2>&1 || { echo 'no-host-tmp: strace is required' >&2; exit 2; }
TMPDIR=$(CDPATH= cd -- "${TMPDIR:?set TMPDIR to a private directory outside /tmp}" && pwd -P)
case $TMPDIR in /tmp|/tmp/*) echo 'no-host-tmp: TMPDIR must be outside /tmp' >&2; exit 2;; esac
export TMPDIR
work=$(mktemp -d "$TMPDIR/relift-no-host-tmp.XXXXXX")
trap 'rm -rf -- "$work"' EXIT
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
export RELIFT_TMP_TRACE="$work/trace" RELIFT_TMP_TRACE_RE='/tmp[/>" ]|= -1 EROFS | execve(at)?[(]'
status=0
sh "$here/../../tools/test-tmp-mount.sh" ro strace -f --seccomp-bpf -y -s 4096 -e trace=file,bind \
    -o '|grep -E "$RELIFT_TMP_TRACE_RE" > "$RELIFT_TMP_TRACE"' -- "$@" || status=$?
if [ ! -s "$work/trace" ]; then
    echo 'no-host-tmp: could not trace the test in a mount namespace' >&2
    exit 2
fi
awk '
    {
        in_tmp = /"\/tmp[\/"]/ || /<\/tmp[\/>][^>]*>, "[^\/]/
        write_open = / (open|openat|openat2)\(/ && /O_(WRONLY|RDWR|CREAT|TRUNC|TMPFILE)/
        write_call = / (creat|mkdir(at)?|mknod(at)?|rename(at2?)?|unlink(at)?|rmdir|link(at)?|symlink(at)?|truncate|[fl]?ch(mod|own)(at2?)?|utime(ns?at|s)?|[l]?(set|remove)xattr|bind)\(/
        if (!(in_tmp && (write_open || write_call)) && !/= -1 EROFS /) next
        print "no-host-tmp: " $0 > "/dev/stderr"
        violation = 1
    }
    END { exit violation }
' "$work/trace" || exit 1
exit "$status"
