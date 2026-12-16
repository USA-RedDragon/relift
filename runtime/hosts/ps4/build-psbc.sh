#!/usr/bin/env bash
# Run in the pinned compiler source tree. Its native Makefile omits these
# Mesa generators, while its Orbis configuration targets the console.
set -euo pipefail
export CONFIG="$(realpath "$(dirname "$0")/psbc.mak")"
make generated
u=src/util
f=$u/format
v=src/vulkan/util
p=src/amd/packets
xml=src/vulkan/registry/vk.xml
python3 "$v/gen_enum_to_str.py" --beta false --xml "$xml" --out-h "$v/vk_enum_to_str.h" \
  --out-c "$v/vk_enum_to_str.c" --out-d "$v/vk_enum_defines.h"
python3 "$v/vk_struct_type_cast_gen.py" --beta false --xml "$xml" --out "$v/vk_struct_type_cast.h"
python3 "$f/u_format_table.py" --enums "$f/u_format.yaml" > "$f/u_format_gen.h"
python3 "$f/u_format_table.py" --header "$f/u_format.yaml" > "$f/u_format_pack.h"
python3 "$f/u_format_table.py" "$f/u_format.yaml" > "$f/u_format_table.c"
python3 "$u/format_srgb.py" > "$u/format_srgb.c"
python3 "$u/process_shader_stats.py" "$u/shader_stats.rnc" "$u/shader_stats.xml" > "$u/shader_stats.h"
for ext in h c; do
  python3 "src/compiler/builtin_types_$ext.py" "src/compiler/builtin_types.$ext"
done
python3 src/amd/common/gfx10_format_table.py "$f/u_format.yaml" src/amd/registers/gfx{10,11}-rsrc.json \
  > src/amd/common/gfx10_format_table.c
for gen in gfx11 gfx12; do
  python3 "$p/parse_cp_pm4_table_data_json.py" "$p/cp_pm4_table_data_$gen.json" \
    "$p/pm4_it_opcodes_$gen.h" "$gen" packets_h > "src/amd/common/amd_cp_packets_$gen.h"
done
make -j"${JOBS:-4}" C11_THREADS_SRCS=src/c11/impl/time.c
