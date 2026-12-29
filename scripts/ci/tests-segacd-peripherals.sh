#!/usr/bin/env bash
. "$(dirname "$0")/lib.sh"

unavailable() {
    if [ "${RELIFT_CI:-0}" = 1 ] || [ -n "${CI:-}" ]; then
        printf 'error: Sega CD native peripheral tests require %s\n' "$1" >&2
        exit 1
    fi
    printf 'skip: Sega CD native peripheral tests require %s\n' "$1" >&2
    exit 0
}

[ "$(uname -s)" = Linux ] || unavailable 'Linux with SDL3 and Xvfb'
for tool in Xvfb cc pkg-config python3 rg zig ninja; do
    command -v "$tool" >/dev/null || unavailable "$tool"
done
pkg-config --exists sdl3 || unavailable 'SDL3 development files (pkg-config sdl3)'

cli=${1:-}
if [ -z "$cli" ]; then
    cargo build --locked -j "${CI_JOBS:-4}" -p relift --bin relift
    cli=${CARGO_TARGET_DIR:-$ROOT/target}/debug/relift
fi
[ -x "$cli" ] || { printf 'error: built relift CLI not executable: %s\n' "$cli" >&2; exit 1; }
cli=$(realpath "$cli")
t=$(mktemp -d "${TMPDIR:-/var/tmp}/scp.XXXXXX")
export TMPDIR=$t RELIFT_AUDIO=null
trap 'rm -rf -- "$t"' EXIT
result=0
for test in segacd-keyboard-ascii.sh segacd-mouse-proof.sh segacd-printer-cmyk.sh; do
    rc=0
    bash "runtime/host/tests/$test" "$cli" || rc=$?
    printf '%s=%s\n' "${test%.sh}" "$rc"
    if [ "$rc" -ne 0 ]; then result=1; fi
done
exit "$result"
