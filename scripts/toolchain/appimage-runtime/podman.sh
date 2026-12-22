#!/usr/bin/env bash
# Internal helper sourced by verify.sh and relink.sh.
set -euo pipefail
recipe=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)
# shellcheck source=/dev/null
. "$recipe/pins.env"

setup_podman() {
    mkdir -p "$1"
    export TMPDIR="$1"
    # Explicit isolated auth file: don't read or write ~/.docker.
    export REGISTRY_AUTH_FILE="$TMPDIR/auth.json"
    (umask 077; printf '{}\n' > "$REGISTRY_AUTH_FILE")
    [[ $(id -u) != 0 && $(podman info --format '{{.Host.Security.Rootless}}') == true ]] || {
        echo 'A rootless Podman user is required' >&2
        return 1
    }
    if ! podman image exists "$IMAGE"; then
        podman pull --authfile "$REGISTRY_AUTH_FILE" --platform linux/amd64 "$IMAGE"
    fi
}

in_container() {
    local zig=$1 inputs=$2 output=$3
    shift 3
    podman run --rm --pull=never --platform linux/amd64 --cgroups=disabled \
        --network=none --read-only --read-only-tmpfs=false --cap-drop=ALL \
        --security-opt=no-new-privileges --hostname=appimage-builder \
        --env TMPDIR=/build/temp --env HOME=/build/home \
        -v "$zig:/zig:ro" -v "$inputs:/inputs:ro" -v "$recipe:/recipe:ro" \
        -v "$output:/build:rw" "$@"
}
