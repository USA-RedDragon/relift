#!/usr/bin/env bash
# Cross-build the runtime and a Game Boy program (or with --guest gba a Game
# Boy Advance program, with --guest n64 a Nintendo 64 program, with --guest
# nds a Nintendo DS program, with --guest sms a Master System program) for one relift
# host target, check the release, and run it where the host can (windows-x64
# under wine).
# For ios-arm64 it also builds SDL3 and libopus for iOS (and unpacks MoltenVK)
# and the program as an unsigned app, with an empty HOME so a developer's own
# signing identity and provisioning profiles are not found, as on a CI runner.
# Usage: gbcross.sh TARGET [gbcross.py options, such as --jobs N or --guest gba]
. "$(dirname "$0")/lib.sh"

target=${1:?usage: gbcross.sh TARGET [gbcross.py options]}
shift
guest=gb
prev=
for a in "$@"; do
  [ "$prev" = --guest ] && guest=$a
  prev=$a
done
work="$CI_WORK/cross-$target"
[ "$guest" = gb ] || work="$work-$guest"
run=()
[ "$target" = windows-x64 ] && run=(--run)
if [ -n "${RELIFT_CROSS_CLI:-}" ]; then
  relift=$RELIFT_CROSS_CLI
  test -x "$relift"
else
  cargo build --locked -p relift
  relift=$(realpath "${CARGO_TARGET_DIR:-target}/debug/relift")
fi
python3 -I runtime/tools/cross/gbcross.py --target "$target" \
  --relift "$relift" --work "$work" ${run[@]+"${run[@]}"} ${@+"$@"}

if [ "$target" = ios-arm64 ]; then
  cache="$work/cache"
  command -v ninja >/dev/null || brew install ninja
  python3 -I runtime/tools/cross/ios_deps.py --cache "$cache" --target ios-arm64
  home="$work/home"
  mkdir -p "$home"
  (cd "$work/proj" && CARGO_HOME="${CARGO_HOME:-$HOME/.cargo}" RUSTUP_HOME="${RUSTUP_HOME:-$HOME/.rustup}" HOME="$home" \
    RELIFT_CACHE_DIR="$cache" RELIFT_SMS_TRACE="$work/exec.tsv" "$relift" build --target ios-arm64)
  app="$cache/projects/proj/build/ios-arm64/proj.app"
  plutil -lint "$app/Info.plist"
  imports=$(nm -u "$app/proj")
  if grep -qx '_dlopen' <<<"$imports"; then
    echo "iOS app imports dlopen" >&2
    exit 1
  fi
  python3 -I runtime/tools/cross/release_guard.py --binary "$app/proj"
fi
