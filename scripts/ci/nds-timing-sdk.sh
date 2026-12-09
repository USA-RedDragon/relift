#!/usr/bin/env bash
# The Nintendo DS timing test ROM that ran on the consoles (check/nds-timing/sdk),
# built in the pinned devkitPro image, through relift and compared with the
# consoles' results (e2e_nds_timing), and its main RAM arbitration build
# (make ARB=1, with short give-ups) the same way. With the argument timing,
# only the timing ROM's tests; with arb, only the arbitration ROM's; with
# none, both.
# The cold optimized build of relift takes most of a job's 15 minutes, so the
# build is its own job: with the argument build, it compiles the test binary
# and relift into the directory NDS_BUILD_DIR (default $CI_WORK/nds-build), and
# timing and arb with NDS_BUILD_DIR set run that binary instead of building.
# Usage: nds-timing-sdk.sh [build|timing|arb]
. "$(dirname "$0")/lib.sh"

part=${1:-all}
case $part in
  all | timing | arb | build) ;;
  *) echo "usage: nds-timing-sdk.sh [build|timing|arb]" >&2; exit 2 ;;
esac

# The workspace crates optimized as their dependencies are: relift lifts the ROM
# about twice as fast as at opt-level 0, without the LTO of a release build;
# no debug info, which is a large share of a cold compile.
profile=(CARGO_PROFILE_NDSTIMING_INHERITS=dev CARGO_PROFILE_NDSTIMING_OPT_LEVEL=2 CARGO_PROFILE_NDSTIMING_DEBUG=0)

# The crates of the other guests' CPUs, GPUs and fonts only have to link: the
# relift that lifts the DS ROM never runs them, so they build at opt-level 0.
# relift-cpu-mips alone took 162 s at opt-level 2, the tail of a cold 4-core
# build that nothing else could overlap.
unused=(relift-cpu-mips relift-cpu-arm64 relift-cpu-ppc relift-cpu-x86-t64-shared
  relift-cpu-x86-t32-shared relift-gpu-nv relift-gpu-sm86
  write-fonts read-fonts skera skrifa)
cfg=()
for c in "${unused[@]}"; do
  cfg+=(--config "profile.ndstiming.package.$c.opt-level=0")
done

if [ "$part" = build ]; then
  out=${NDS_BUILD_DIR:-$CI_WORK/nds-build}
  rm -rf "$out"
  mkdir -p "$out"
  exe=$(env "${profile[@]}" cargo test -p relift --locked "${cfg[@]}" --profile ndstiming --test e2e_nds_timing \
    --no-run --message-format json |
    python3 -I -c 'import json, sys
for line in sys.stdin:
    m = json.loads(line)
    if m.get("reason") == "compiler-artifact" and m.get("executable") and m["target"]["name"] == "e2e_nds_timing":
        print(m["executable"])')
  [ -n "$exe" ] || { echo "no e2e_nds_timing executable built" >&2; exit 1; }
  env "${profile[@]}" cargo build -p relift --locked "${cfg[@]}" --profile ndstiming --bin relift
  cp "$exe" "$out/e2e_nds_timing"
  cp "$ROOT/target/ndstiming/relift" "$out/relift"
  ls -l "$out"
  exit 0
fi

DEVKITARM_IMAGE=devkitpro/devkitarm@sha256:116afba8df8453961de2936ffab20dd441edf4d682856c1ec8b0e53d7ed0bbf5
OWNER="$(id -u):$(id -g)"
export OWNER PART=$part

src="$CI_WORK/nds-timing-sdk"
arb="$CI_WORK/nds-timing-arb"
rm -rf "$src" "$arb"
mkdir -p "$src" "$arb"
cp -r "$ROOT/check/nds-timing/." "$src/"
cp -r "$ROOT/check/nds-timing/." "$arb/"
docker pull -q "$DEVKITARM_IMAGE" >/dev/null
docker run --rm "${DOCKER_CPUS[@]}" -v "$src:/src" -v "$arb:/arb" -w /src/sdk -e OWNER -e PART "$DEVKITARM_IMAGE" bash -euo pipefail -c '
  trap "chown -R \"\$OWNER\" /src /arb" EXIT
  [ "$PART" = arb ] || make relift-hwtest-ntr.nds
  [ "$PART" = timing ] || make -C /arb/sdk ARB=1 ARB_SPINS=16384u ARB_WAIT9=4194304u relift-hwtest-ntr.nds
'

filter=()
case $part in
  timing) filter=(--skip main_ram_waits_for_the_other_cpus_stream_to_end_as_on_the_consoles) ;;
  arb) filter=(main_ram_waits_for_the_other_cpus_stream_to_end_as_on_the_consoles --exact) ;;
esac
roms=()
[ "$part" = arb ] || roms+=(RELIFT_NDS_TIMING_ROM="$src/sdk/relift-hwtest-ntr.nds")
[ "$part" = timing ] || roms+=(RELIFT_NDS_ARB_ROM="$arb/sdk/relift-hwtest-ntr.nds")
if [ -n "${NDS_BUILD_DIR:-}" ]; then
  # The binaries the build job made, run in the package directory as cargo does.
  chmod +x "$NDS_BUILD_DIR/e2e_nds_timing" "$NDS_BUILD_DIR/relift"
  tmp="$CI_WORK/nds-test-tmp"
  mkdir -p "$tmp"
  cd "$ROOT/relift"
  env "${roms[@]}" RELIFT_TEST_BIN="$NDS_BUILD_DIR/relift" RELIFT_TEST_TMP="$tmp" \
    "$NDS_BUILD_DIR/e2e_nds_timing" --nocapture "${filter[@]}" | tee "$CI_WORK/nds-test.out"
  # A test step that runs no tests is a failure.
  grep -Eq '^test result: ok\. [1-9][0-9]* passed' "$CI_WORK/nds-test.out"
else
  env "${roms[@]}" "${profile[@]}" \
    cargo test -p relift --locked "${cfg[@]}" --profile ndstiming --test e2e_nds_timing -- --nocapture "${filter[@]}"
fi
