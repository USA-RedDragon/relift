#!/bin/sh
set -eu
if [ $# -lt 1 ] || [ $# -gt 2 ]; then
    echo "usage: gpus/amdgpu/gen/regen.sh XML_ZIP [kat|check-kat]" >&2
    exit 2
fi
gen=gpus/amdgpu/gen
python3 -I "$gen/xml2table.py" "$1" amdgpu_isa_rdna2.xml gfx10_3 "$gen/gfx10_3.tsv"
python3 -I "$gen/table2rs.py" "$gen/gfx10_3.tsv" gpus/amdgpu/src/gfx10_3/table.rs
cargo fmt -p relift-gpu-amdgpu
case "${2:-}" in
kat) python3 -I "$gen/kat.py" "$gen/gfx10_3.tsv" gfx1030 gpus/amdgpu/tests/kat/gfx1030.tsv ;;
check-kat) python3 -I "$gen/kat.py" "$gen/gfx10_3.tsv" gfx1030 gpus/amdgpu/tests/kat/gfx1030.tsv --check ;;
"") ;;
*) echo "regen.sh: unknown step $2" >&2; exit 2 ;;
esac
