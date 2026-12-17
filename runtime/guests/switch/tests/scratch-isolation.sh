#!/bin/sh
# Check that each fixture-owning Switch test removes its own scratch.
set -eu
suite=$1
root=$(mktemp -d "${TMPDIR:-/tmp}/scratch-isolation-XXXXXX")
trap 'rm -rf -- "$root"' EXIT HUP INT TERM
status=0
for name in nvn_an_image_past_the_old_array_size_keeps_its_own_slot nvn_vertex_store_direct save_dir_defaults_then_flag_then_env save_dir_falls_back_to_the_user_folder_of_the_app; do
    mkdir "$root/$name"
    if ! TMPDIR="$root/$name" "$suite" "$name"; then
        status=1
    fi
    if [ -n "$(ls -A "$root/$name")" ]; then
        printf 'scratch left by %s:\n' "$name" >&2
        ls -A "$root/$name" >&2
        status=1
    fi
done
exit "$status"
