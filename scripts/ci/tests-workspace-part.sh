#!/usr/bin/env bash
# One part of the workspace tests of every crate but relift, for the hosted
# macOS runners. A crate lands in a part by where its manifest lives:
#   cpus    cpus/: the CPU lifters, generators and their tests
#   switch  gpus/ and guests/switch/: the zstd, font and shader dependencies
#   x86     cpus/x86/ and guests/linux/guest: the generated x86 templates and
#           the one crate besides relift that builds on them
#   core    core/, override/ and testguest
#   handhelds  guests/gb, gba, n64, nds and sms
#   gc      guests/gc: the GameCube guest without relift-gc's emitted-C tests
#   gc-emitted  relift-gc's emitted-C tests alone, but the two libogc Wii boots
#   gc-wii-1/2  the two libogc Wii boot tests of relift-gc's emitted-C tests, one each (each builds and runs a whole Wii boot)
#   wiiu-1/2/3  guests/wiiu: the Wii U guest, its five GX2 frame tests dealt 1/2/2 over three parts
#   rest    every other crate
# Every crate is in exactly one part: the others' crates are matched first and
# rest takes the remainder, so a new crate needs no entry here. With no
# argument, or all, every part's crates run in one go.
# Usage: tests-workspace-part.sh [cpus|switch|x86|core|handhelds|gc|gc-emitted|gc-wii-1|gc-wii-2|wiiu-1|wiiu-2|wiiu-3|rest|all]
. "$(dirname "$0")/lib.sh"

part=${1:-all}
case $part in
  cpus | switch | core | handhelds | gc | gc-emitted | gc-wii-1 | gc-wii-2 | wiiu-1 | wiiu-2 | wiiu-3 | rest | x86 | all) ;;
  *) echo "usage: tests-workspace-part.sh [cpus|switch|core|handhelds|gc|gc-emitted|gc-wii-1|gc-wii-2|wiiu-1|wiiu-2|wiiu-3|rest|x86|all]" >&2; exit 2 ;;
esac

# part_of RELATIVE-MANIFEST-DIR: the part the crate there belongs to.
part_of() {
  case $1 in
    cpus/x86 | cpus/x86/* | guests/linux/guest) echo x86 ;;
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
count=0
list=$(meta_jq '.workspace_members as $m | .packages[] | select(.id as $i | $m | index($i)) | [.name, (.manifest_path | rtrimstr("/Cargo.toml"))] | @tsv')
while IFS=$'\t' read -r name dir; do
  [ "$name" != relift ] || continue
  count=$((count + 1))
  [ "$part" = all ] || [ "$(part_of "${dir#"$ROOT"/}")" = "$(echo "$part" | sed -e s/-[0-9]$// -e s/-wii$// -e s/-emitted$//)" ] || continue
  args+=(-p "$name")
done <<<"$list"
[ ${#args[@]} -gt 0 ] || { echo "no crates in part $part ($count crates in the workspace)" >&2; exit 1; }

case $part in
  gc-emitted) cargo test --locked -p relift-gc --test emitted -- --skip wii_libogc_boots_through_ios_and_draws_a_frame --skip wii_wpad_reads_buttons_ir_and_the_nunchuk ;;
  gc-wii-1) cargo test --locked -p relift-gc --test emitted -- --exact wii_libogc_boots_through_ios_and_draws_a_frame ;;
  gc-wii-2) cargo test --locked -p relift-gc --test emitted -- --exact wii_wpad_reads_buttons_ir_and_the_nunchuk ;;
  wiiu-1) cargo test --locked -p relift-wiiu-formats -p relift-wiiu -- --skip the_gx2_triangle_frame_is_cemus --skip the_gx2_gyro_cube_frame_is_cemus --skip the_gx2_cull_frame_is_cemus --skip the_gx2_blend_frame_is_close_to_cemus ;;
  wiiu-2) cargo test --locked -p relift-wiiu --test run -- --exact the_gx2_triangle_frame_is_cemus the_gx2_gyro_cube_frame_is_cemus ;;
  wiiu-3) cargo test --locked -p relift-wiiu --test run -- --exact the_gx2_cull_frame_is_cemus the_gx2_blend_frame_is_close_to_cemus ;;
  gc) cargo test --locked -p relift-gc-formats && cargo test --locked -p relift-gc --lib --test discovery --test spike --test trace ;;
  *) cargo test --locked "${args[@]}" ;;
esac
# The x86 part also runs relift's emitted x86 C tests (tests-x86.sh).
[ "$part" != x86 ] || cargo test --locked -p relift --test emit_x86 --test emit_x86_fp --test emit_x86_avx --test emit_x64
