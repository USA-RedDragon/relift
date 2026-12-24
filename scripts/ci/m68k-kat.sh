#!/usr/bin/env bash
. "$(dirname "$0")/lib.sh"

cargo test --locked -p relift --test m68k_kat -- --nocapture
