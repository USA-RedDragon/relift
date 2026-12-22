#!/usr/bin/env bash
# Scan the finished release files, not the sources or Cargo's build cache.
set -euo pipefail
root=$(cd "$(dirname "$0")/../.." && pwd)
exec cargo run --manifest-path "$root/Cargo.toml" --locked --release --quiet -p relift-keyguard -- "$@"
