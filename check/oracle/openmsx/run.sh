#!/usr/bin/env bash
set -eu
bin=$1; rom=$2; type=$3; out=$4
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
mkdir -p "$work/home" "$work/user"
for run in 1 2; do
  HOME=$work/home OPENMSX_USER_DATA=$work/user OPENMSX_SYSTEM_DATA=$(dirname "$bin")/../share \
    SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy OUT=$work/ram.txt \
    "$bin" -machine C-BIOS_MSX1 -cart "$rom" -romtype "$type" -script "$(dirname "$0")/sram.tcl" >/dev/null 2>&1
  f=$(find "$work/home" -name '*.SRAM')
  cp "$f" "$out.run$run"
  sha256sum "$out.run$run"
done
