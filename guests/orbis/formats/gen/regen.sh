#!/bin/sh
set -eu
if [ $# -lt 1 ] || [ $# -gt 2 ]; then
    echo "usage: guests/orbis/formats/gen/regen.sh SOURCES_DIR [--check]" >&2
    exit 2
fi
python3 -I guests/orbis/formats/gen/names.py "$@"
python3 -I runtime/guests/orbis/gen/nids.py --check
