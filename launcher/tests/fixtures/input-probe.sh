#!/bin/sh
# Record every child invocation, even one that omitted the binding entirely.
set -eu
printf '%s\n' "$@" >> ../ran
test -z "${RELIFT_NDS_ROM+x}"
if [ "$1" = --original ]; then
    cat "$3" > ../bytes
fi
