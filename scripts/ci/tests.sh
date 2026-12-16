#!/usr/bin/env bash
# The workspace tests for hosts that run no other checks (macOS), in parts
# that together run what `cargo test --workspace` does:
#   workspace  every crate but relift, in three parts (workspace cpus,
#              workspace switch, workspace rest) because one job over all of
#              them, cold, built the dependencies for 9 minutes and ran the
#              tests for 5 on a hosted three-core runner
#   relift     the relift crate without its end-to-end targets, in two
#              parts (relift 1, relift 2) as tests-relift.sh deals them
#   e2e-slow   the end-to-end targets that take longest
#   e2e-gb     the Game Boy end-to-end target (seven cartridge builds), in
#              two parts (e2e-gb 1, e2e-gb 2)
#   e2e-tiny   the end-to-end targets of the hand-assembled Switch programs
#   e2e-rest   the other end-to-end targets
#   e2e-tools  the end-to-end targets that need LLVM's tools and gdb
#   e2e-linux  the Linux end-to-end target, in three parts (corpus, dynamic,
#              small: together they passed 15 minutes on four cores)
#   e2e-mods   the mods end-to-end target
. "$(dirname "$0")/lib.sh"

case ${1:-} in
  workspace) scripts/ci/tests-workspace-part.sh "${2:-}" ;;
  relift) scripts/ci/tests-relift.sh "${2:-}" ;;
  e2e-slow) scripts/ci/tests-relift-e2e.sh slow ;;
  e2e-gb) scripts/ci/tests-relift-e2e.sh "gb-${2:?usage: tests.sh e2e-gb 1|2}" ;;
  e2e-tiny) scripts/ci/tests-relift-e2e.sh tiny ;;
  e2e-rest) scripts/ci/tests-relift-e2e.sh rest ;;
  e2e-tools) scripts/ci/tests-relift-e2e.sh tools ;;
  e2e-linux) scripts/ci/tests-relift-e2e.sh "linux-${2:?usage: tests.sh e2e-linux build|corpus-1..6|dynamic|small}" ;;
  e2e-mods) scripts/ci/tests-relift-e2e.sh mods ;;
  *) echo "usage: tests.sh workspace cpus|workspace switch|workspace core|workspace handhelds|workspace gc|workspace gc-emitted|workspace gc-wii-1|workspace gc-wii-2|workspace wiiu-1|workspace wiiu-2|workspace wiiu-3|workspace rest|workspace x86|relift 1|relift 2|e2e-slow|e2e-gb 1|e2e-gb 2|e2e-tiny|e2e-tools|e2e-rest|e2e-linux build|e2e-linux corpus-1..6|e2e-linux dynamic|e2e-linux small|e2e-mods" >&2; exit 2 ;;
esac
