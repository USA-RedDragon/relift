#!/usr/bin/env bash
# Regenerate the Sail templates in a copy of the tree and check they match
# the committed ones. The copy keeps a parallel lint.sh from compiling
# half-written templates.
. "$(dirname "$0")/lib.sh"

consumers=$(meta_jq '.workspace_root as $root | .packages[] |
  select(any(.dependencies[]; .path == ($root + "/core/sail"))) |
  .manifest_path | ltrimstr($root + "/") | rtrimstr("Cargo.toml") + "regen.sh"')
printf '%s\n' "$consumers" | sort >"$CI_WORK/sail-expected"
awk '{ i = 1; while ($i ~ /^[A-Z_]+=/) i++; if ($i ~ /^cpus\/.*\/gen\/regen\.sh$/) print $i }' \
  scripts/ci/generated.sh | sort >"$CI_WORK/sail-scheduled"
diff -u "$CI_WORK/sail-expected" "$CI_WORK/sail-scheduled"

src="$CI_WORK/generated-src"
rm -rf "$src"
mkdir -p "$src"
git ls-files -z | rsync -a --delete --from0 --files-from=- "$ROOT/" "$src/"
cd "$src"
cp -a cpus original-cpus
export CARGO_TARGET_DIR="$CI_WORK/generated-target"

cpus/arm64/gen/fetch-sail.sh "$CI_WORK/sail" >/dev/null
CARGO_PROFILE_DEV_OPT_LEVEL=1 cpus/arm64/gen/regen.sh "$CI_WORK/sail/lib" "$CI_WORK/sail/model"
cpus/sm83/gen/regen.sh "$CI_WORK/sail/lib"
cpus/z80/gen/regen.sh "$CI_WORK/sail/lib"
cpus/dalvik/gen/regen.sh "$CI_WORK/sail/lib"
cpus/mos6502/gen/regen.sh "$CI_WORK/sail/lib"
cpus/m6809/gen/regen.sh "$CI_WORK/sail/lib"
cpus/w65c816/gen/regen.sh "$CI_WORK/sail/lib"
cpus/spc700/gen/regen.sh "$CI_WORK/sail/lib"
cpus/cp1610/gen/regen.sh "$CI_WORK/sail/lib"
cpus/tlcs900h/gen/regen.sh "$CI_WORK/sail/lib"
cpus/mcs48/gen/regen.sh "$CI_WORK/sail/lib"
cpus/f8/gen/regen.sh "$CI_WORK/sail/lib"
cpus/s1c88/gen/regen.sh "$CI_WORK/sail/lib"
cpus/ppc/gen/regen.sh "$CI_WORK/sail/lib"
cpus/spu/gen/regen.sh "$CI_WORK/sail/lib"
cpus/teak/gen/regen.sh
cpus/arm32/gen/fetch-sail.sh "$CI_WORK/sail-arm32" >/dev/null
cpus/arm32/gen/regen.sh "$CI_WORK/sail-arm32/lib" "$CI_WORK/sail-arm32/model"
cpus/mips/gen/fetch-sail.sh "$CI_WORK/sail-mips" >/dev/null
cpus/mips/gen/regen.sh "$CI_WORK/sail-mips/lib" "$CI_WORK/sail-mips/model"
cpus/rsp/gen/regen.sh "$CI_WORK/sail-mips/lib" "$CI_WORK/sail-mips/model"
cpus/riscv/gen/fetch-sail.sh "$CI_WORK/sail-riscv" >/dev/null
cpus/riscv/gen/regen.sh "$CI_WORK/sail-riscv/lib" "$CI_WORK/sail-riscv/model"
cpus/x86/gen/fetch-model.sh "$CI_WORK/sail-x86" >/dev/null
cpus/x86/gen/regen.sh "$CI_WORK/sail/lib" "$CI_WORK/sail-x86/model"
cpus/x86/v30mz/gen/regen.sh "$CI_WORK/sail/lib"
cpus/m68k/gen/fetch-sail.sh "$CI_WORK/sail-m68k" >/dev/null
cpus/m68k/gen/regen.sh "$CI_WORK/sail/lib" "$CI_WORK/sail-m68k/model"
cpus/sh/gen/regen.sh "$CI_WORK/sail/lib"
cpus/v810/gen/regen.sh "$CI_WORK/sail/lib"
cpus/avm2/gen/regen.sh "$CI_WORK/sail/lib"
amdisa=$(gpus/amdgpu/gen/fetch-xml.sh "$CI_WORK/amdgpu-isa")
if command -v llvm-mc >/dev/null; then
  gpus/amdgpu/gen/regen.sh "$amdisa" check-kat
else
  gpus/amdgpu/gen/regen.sh "$amdisa"
fi
guests/vita/nids/gen/fetch.sh "$CI_WORK/vita-nids" >/dev/null
guests/vita/nids/gen/regen.sh "$CI_WORK/vita-nids/db"
guests/orbis/formats/gen/fetch.sh "$CI_WORK/orbis-nid-names" >/dev/null
guests/orbis/formats/gen/regen.sh "$CI_WORK/orbis-nid-names"
cpus/jvm/gen/regen.sh "$CI_WORK/sail/lib"
cargo run --locked -q -p relift-cpu-jvm-gen --bin relift-jvm-natives -- runtime/cpus/jvm

fail=0
diff -ru original-cpus cpus || fail=1
for p in guests/vita/nids/src/generated.rs guests/orbis/formats/src/names.tsv \
  runtime/cpus/jvm/natives_gen.h runtime/cpus/jvm/natives_gen.c \
  gpus/amdgpu/gen/gfx10_3.tsv gpus/amdgpu/src/gfx10_3/table.rs; do
  diff -r -u "$ROOT/$p" "$src/$p" || fail=1
done
exit "$fail"
