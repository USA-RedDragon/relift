set -eu

root=$(CDPATH='' cd -- "$(dirname -- "$0")/../.." && pwd)
cli=${1:-relift}
export RELIFT_AUDIO=null

for guest in switch gb nds; do
    (
        cd "$root/check/mod-api/$guest"
        "$cli" --runtime-dir "$root/runtime" mods check
    )
done
