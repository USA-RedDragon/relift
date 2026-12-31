#!/usr/bin/env bash
# Regenerate the Sail templates in a copy of the tree and check they match
# the committed ones. The copy keeps a parallel lint.sh from compiling
# half-written templates.
. "$(dirname "$0")/lib.sh"

src="$CI_WORK/generated-src"
rm -rf "$src"
mkdir -p "$src"
git ls-files -z | rsync -a --delete --from0 --files-from=- "$ROOT/" "$src/"
cd "$src"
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
for p in cpus/arm64/src/lift/sail/generated cpus/sm83/src/lift/sail/generated.rs \
  cpus/arm32/src/decode/generated.rs cpus/arm32/src/lift/generated \
  cpus/mips/src/vr4300/decode/generated.rs cpus/mips/src/vr4300/lift/generated \
  cpus/mips/src/r3000a/decode/generated.rs cpus/mips/src/r3000a/lift/generated \
  cpus/mips/src/r5900/decode/generated.rs cpus/mips/src/r5900/lift/generated \
  cpus/mips/src/allegrex/decode/generated.rs cpus/mips/src/allegrex/lift/generated \
  cpus/rsp/src/decode/generated.rs cpus/rsp/src/lift/generated \
  cpus/riscv/src/decode/generated.rs cpus/riscv/src/lift/generated \
  cpus/z80/src/lift/generated.rs cpus/z80/src/lift/generated_r800.rs cpus/dalvik/src/lift/generated.rs cpus/jvm/src/lift/generated.rs cpus/mos6502/src/lift/generated.rs cpus/m6809/src/lift/generated.rs cpus/w65c816/src/lift/generated.rs cpus/spc700/src/lift/generated.rs cpus/tlcs900h/src/lift/generated.rs cpus/x86/v30mz/src/lift/generated cpus/mcs48/src/lift/generated.rs cpus/f8/src/lift/generated.rs cpus/s1c88/src/lift/generated.rs cpus/ppc/src/decode/generated.rs cpus/ppc/src/lift/generated.rs \
  cpus/cp1610/src/lift/generated.rs \
  cpus/x86/src/lift/generated cpus/x86/gen/missing.txt \
  cpus/x86/src/lift/generated64 cpus/x86/gen/missing64.txt \
  cpus/x86/src/lift/generated_sys cpus/x86/gen/missing-sys.txt cpus/x86/rt/src/lift/encoding_sys.rs \
  cpus/x86/templates cpus/spu/src/lift/generated.rs cpus/m68k/src/lift/generated cpus/m68k/src/lift/generated070 cpus/m68k/src/lift/generated008 \
  cpus/sh/src/decode/generated.rs cpus/sh/src/lift/generated.rs \
  cpus/v810/src/decode/generated.rs cpus/v810/src/lift/generated.rs \
  cpus/avm2/src/lift/generated.rs \
  guests/vita/nids/src/generated.rs guests/orbis/formats/src/names.tsv \
  runtime/cpus/jvm/natives_gen.h runtime/cpus/jvm/natives_gen.c \
  gpus/amdgpu/gen/gfx10_3.tsv gpus/amdgpu/src/gfx10_3/table.rs; do
  diff -r -u "$ROOT/$p" "$src/$p" || fail=1
done
exit "$fail"