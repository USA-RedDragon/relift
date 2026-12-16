#!/usr/bin/env bash
# The workspace tests of every crate but relift (tests-relift.sh and
# tests-relift-e2e.sh run those) and the x86 crates (relift-cpu-x86 and its rt
# and gen, and relift-linux, the one crate that needs the generated x86
# templates: tests-x86.sh runs them), in parts of about equal time on a hosted
# runner. A crate lands in a part by where its manifest lives:
#   cpus    cpus/ (but the x86 crates): the CPU lifters, generators and KATs
#   switch  gpus/ and guests/switch/: the GPU translators and the Switch guest
#   core    core/, override/ and testguest: the lifter's own crates
#   handhelds  guests/gb, gba, n64, nds and sms: the handheld guests
#   gc      guests/gc: the GameCube guest without relift-gc's emitted-C tests
#   gc-emitted  relift-gc's emitted-C tests alone, but the two libogc Wii boots
#   gc-wii-1/2  the two libogc Wii boot tests of relift-gc's emitted-C tests, one each (each builds and runs a whole Wii boot)
#   wiiu-1/2/3  guests/wiiu: the Wii U guest, its five GX2 frame tests (lavapipe) dealt 1/2/2 over three parts
#   rest    every other crate
# Every crate is in exactly one part: rest takes what the others do not, so a
# new crate needs no entry here; the script fails when the parts do not cover
# the crates exactly once. With no argument, or all, every part runs in one go.
# Usage: tests-workspace.sh [cpus|switch|core|handhelds|gc|gc-emitted|gc-wii-1|gc-wii-2|wiiu-1|wiiu-2|wiiu-3|rest|all]
. "$(dirname "$0")/lib.sh"

part=${1:-all}
case $part in
  cpus | switch | core | handhelds | gc | gc-emitted | gc-wii-1 | gc-wii-2 | wiiu-1 | wiiu-2 | wiiu-3 | rest | all) ;;
  *) echo "usage: tests-workspace.sh [cpus|switch|core|handhelds|gc|gc-emitted|gc-wii-1|gc-wii-2|wiiu-1|wiiu-2|wiiu-3|rest|all]" >&2; exit 2 ;;
esac

# part_of RELATIVE-MANIFEST-DIR: the part the crate there belongs to, or
# "elsewhere" for the crates other scripts test.
part_of() {
  case $1 in
    relift | cpus/x86 | cpus/x86/rt | cpus/x86/gen | guests/linux/guest) echo elsewhere ;;
    cpus/*) echo cpus ;;
    gpus/* | guests/switch/*) echo switch ;;
    core/* | override/* | testguest) echo core ;;
    guests/gb/* | guests/gba/* | guests/n64/* | guests/nds/* | guests/sms/*) echo handhelds ;;
    guests/gc/*) echo gc ;;
    guests/wiiu/*) echo wiiu ;;
    *) echo rest ;;
  esac
}

args=()
declare -A seen=()
list=$(meta_jq '.workspace_members as $m | .packages[] | select(.id as $i | $m | index($i)) | [.name, (.manifest_path | rtrimstr("/Cargo.toml"))] | @tsv')
while IFS=$'\t' read -r name dir; do
  p=$(part_of "${dir#"$ROOT"/}")
  seen[$p]=$((${seen[$p]:-0} + 1))
  [ "$p" != elsewhere ] || continue
  [ "$part" = all ] || [ "$p" = "$(echo "$part" | sed -e s/-[0-9]$// -e s/-wii$// -e s/-emitted$//)" ] || continue
  args+=(-p "$name")
done <<<"$list"
[ "${seen[elsewhere]:-0}" -eq 5 ] || { echo "tests-workspace.sh: ${seen[elsewhere]:-0} crates tested elsewhere, want 5 (relift, the 3 x86 crates, relift-linux)" >&2; exit 1; }
[ ${#args[@]} -gt 0 ] || { echo "tests-workspace.sh: no crates in part $part" >&2; exit 1; }
echo "part $part: $((${#args[@]} / 2)) crates (cpus ${seen[cpus]:-0}, switch ${seen[switch]:-0}, core ${seen[core]:-0}, handhelds ${seen[handhelds]:-0}, gc ${seen[gc]:-0}, wiiu ${seen[wiiu]:-0}, rest ${seen[rest]:-0})"

# The SPIR-V the GPU translator writes is checked by the pinned spirv-val,
# never skipped.
spirv_val=$(spirv_val_dir)
export PATH="$spirv_val:$PATH" RELIFT_SPIRV_VAL_REQUIRE=1
case $part in
  gc-emitted) cargo test --locked -p relift-gc --test emitted -- --skip wii_libogc_boots_through_ios_and_draws_a_frame --skip wii_wpad_reads_buttons_ir_and_the_nunchuk ;;
  gc-wii-1) cargo test --locked -p relift-gc --test emitted -- --exact wii_libogc_boots_through_ios_and_draws_a_frame ;;
  gc-wii-2) cargo test --locked -p relift-gc --test emitted -- --exact wii_wpad_reads_buttons_ir_and_the_nunchuk ;;
  wiiu-1) cargo test --locked -p relift-wiiu-formats -p relift-wiiu -- --skip the_gx2_triangle_frame_is_cemus --skip the_gx2_gyro_cube_frame_is_cemus --skip the_gx2_cull_frame_is_cemus --skip the_gx2_blend_frame_is_close_to_cemus ;;
  wiiu-2) cargo test --locked -p relift-wiiu --test run -- --exact the_gx2_triangle_frame_is_cemus the_gx2_gyro_cube_frame_is_cemus ;;
  wiiu-3) cargo test --locked -p relift-wiiu --test run -- --exact the_gx2_cull_frame_is_cemus the_gx2_blend_frame_is_close_to_cemus ;;
  gc) cargo test --locked -p relift-gc-formats && cargo test --locked -p relift-gc --lib --test discovery --test spike --test trace ;;
  all) cargo test --locked "${args[@]}" ;;
  *) cargo test --locked "${args[@]}" ;;
esac
