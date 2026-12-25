#!/bin/sh
set -eu
if [ $# -ne 1 ]; then
    echo "usage: guests/vita/nids/gen/regen.sh DB_DIR" >&2
    exit 2
fi
target=${CARGO_TARGET_DIR:-target}
cargo build --locked -q --release -p relift-vita-nids-gen
"$target/release/relift-vita-nids-gen" "$1" guests/vita/nids/src/generated.rs
cargo fmt -p relift-vita-nids
