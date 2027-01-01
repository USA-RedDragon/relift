#!/bin/sh
set -eu
cargo run --locked -q -p relift-cpu-teak-gen > cpus/teak/src/generated.rs.new
cargo run --locked -q -p relift-cpu-teak-gen -- control > cpus/teak/src/lift/control.rs.new
mv cpus/teak/src/generated.rs.new cpus/teak/src/generated.rs
mv cpus/teak/src/lift/control.rs.new cpus/teak/src/lift/control.rs
