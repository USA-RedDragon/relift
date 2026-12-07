# Scarlet census: what refused and what each form does

Pokémon Scarlet (0100a3d008c5c000, base 1.0.0) records 4,179 SM53 programs
(`RELIFT_NVN_RECORD=1`). With the RTX 3090's `device.json` the translator at
2383570f1 refused 2,917 of them. `cargo run --release -p relift-gpu-table
--example census -- <shaders dir> <device.json> --probe` lists every
program's refusal, and with `--probe` the translator's own refusals behind the
lowering's and every instruction that stops.

## Histogram

Programs per refusal class (a program can be in several):

| class | programs |
|---|---|
| FCMP (no lowering) | 1,246 |
| ISCADD with a negated operand | 1,181 |
| I2I (no lowering) | 1,073 |
| TLDS of a 2D array | 1,064 |
| TEX with an implicit LOD in a vertex program | 493 (488 alone) |
| BFI with the control in a register, the base in a constant | 423 |
| condition code: BRA on NEU without two free predicates | 276 |
| condition code: FSET.CC without two free predicates | 268 |
| S2R SR_Y_DIRECTION | 66 |
| IADD3 with .RS (no lowering) | 26 |
| F2F.SAT | 24 |
| HADD2 with an F32 or merge output | 19 |
| condition code: EXIT on a test | 19 |
| condition code: ISET.CC without two free predicates | 16 |
| LDL, STL (no lowering) | 16 each |
| condition code: CSETP (no lowering) | 5 |
| condition code: BRK on a test | 3 |
| SUST.B, SURED.B | 1 each |
| a carved word that is no instruction (0) | 1 |

After this change 4,176 translate (spirv-val, Vulkan 1.2, clean on every
one); SUST.B, SURED.B and the carve error remain. With the bindless surface
store and reduction lowered (see LOWERING.md, SUST_B and SURED_B) 4,178
translate; only the carve error remains.

## Sources

Facts only, no code: envytools `envydis/gm107.c` at f102b82 (MIT; operand
order and bit names), Mesa's nouveau codegen
`src/gallium/drivers/nouveau/codegen/nv50_ir_emit_gm107.cpp` and
`nv50_ir_ra.cpp`, Mesa NAK `src/nouveau/compiler/nak_nir.c` and NIR's
`nir.h` (Mesa 53798a9, MIT), Ryujinx's shader translator
`src/Ryujinx.Graphics.Shader/Instructions/*.cs` at 6639e2d (MIT), the GLSL
4.60 specification, and yuzu's `EmitYDirection` (as a fact about its value).

## Each class

- **FCMP** `Rd, A, B, C`: `Rd = A` where `C cmp 0.0` holds, else `B`.
  Ryujinx `EmitFcmp` (InstEmitFloatComparison.cs) compares its third source
  with zero; nouveau `emitFCMP` encodes the compared value as the third
  source and reverses the test to negate it; envydis prints `REG_39` (or the
  constant) last. `.FTZ` (bit 47) flushes a denormal C. The comparison is
  FSETP's (ordered tests false on a NaN, unordered true), the chosen bits
  move unchanged. FcmpRc takes B from SrcC and C from the constant.
- **ISCADD** negation: bit 49 negates A, bit 48 negates B (envydis
  `ON(49, neg) REG_08, ON(48, neg)`; nouveau `emitNEG(0x31, src(0))`,
  `emitNEG(0x30, src(2))`); Ryujinx negates A after the shift. `-(a << s)`
  equals `(-a) << s` modulo 2^32, so it is SM86 LEA's negated operand. Both
  bits: Ryujinx reads `.PO`, envydis two negations; no census word, it
  stops. With `.CC` a negation stops (the carry of `~x + 1` at `x = 0`).
- **I2I**: Ryujinx `EmitI2I` (InstEmitConversion.cs): the byte or half
  ByteSel selects (nouveau's sub-op field 41), extended by the source type,
  wrapping `.ABS` (bit 49) then `.NEG` (bit 45), `.SAT` (bit 50) a clamp to
  the destination type, `.CC` (bit 47) the zero and sign flags; nouveau's
  `emitI2I` names the type fields (bits 8 to 13). Ryujinx writes the whole
  word without `.SAT`, so narrowing without it stops, as does `.SAT` across
  signedness (Ryujinx clamps a negative source as unsigned).
- **TLDS 2D array** (target 8): the layer from Ra, x and y from Rb and
  Rb + 1, level zero: Ryujinx's `Texture2DArrayLodZero` sources, and
  nouveau's register constraints for `TXF` on `TEX_TARGET_2D_ARRAY` keep the
  layer alone and condense the coordinates (`handleScalarTexGM107`).
- **Implicit LOD outside a fragment program**: GLSL 4.60 section 8.9 (Texture
  Functions): only fragment shaders compute an automatic level of detail;
  other stages behave as though the base level of detail were zero. NVIDIA's
  compiler leaves such a TEX in Scarlet's vertex programs; Mesa's NVIDIA
  compiler NAK sets `lower_invalid_implicit_lod`, which NIR documents as an
  explicit LOD of 0 in stages without implicit derivatives. The translator
  samples at LOD 0, or at the bias for `.LB` (base 0 plus the bias; the
  sampler's own bias and clamps still apply as in hardware). A LOD clamp and
  TMML still refuse there.
- **BFI register-constant**: the control from SrcC, the base from the
  constant (Ryujinx `BfiRc`; envydis `REG_39, C34_RZ_O14_20`).
- **Condition code**: four flags, zero, sign, carry, overflow, kept as
  predicates past PT (P8 to P11), and each test of several flags as a
  predicate of its own (P16 + test) that every flag write computes again.
  The tests are Ryujinx's `GetCondition` (InstEmitConditionCode.cs); FSET,
  ISET and I2I set zero and sign from their result (`SetZnFlags`;
  `SetFPZnFlags` for FSET.BF gives the same flags for 1.0 and 0), IADD and
  ISCADD the carry (`SetIaddFlags`; the lowering keeps the carry only and
  stops a carry write in a program that reads another flag). BRA, BRK, SYNC
  and KIL take the test as a condition; EXIT on a test with a guard branches
  to an EXIT after the code. The CSM and FCSM tests read clip state and
  stop (FCSM_TR on EXIT stays a NOP). The flags start clear.
- **SR_Y_DIRECTION** (0x12, envydis `y_direction`): 1.0, or -1.0 where the
  3D window origin negates Y (Ryujinx `YControl.NegateY`), which NVN sets
  for the lower-left origin; yuzu's `EmitYDirection` gives `y_negate ? -1 :
  1`. Ryujinx reads 1.0 (a TODO). It is the specialization constant 0x402,
  which the runtime sets from `nvnDeviceSetWindowOriginMode`'s mode.
- **IADD3** `.RS`, `.LS` and halves: Ryujinx `EmitIadd3`: each source's
  half, negated, A + B shifted right or left 16, plus C; envydis names
  rs/ls (bits 37, 38) and h0/h1 per source.
- **F2F.SAT**: Ryujinx saturates the rounded value (NaN to 0).
- **HADD2** outputs: F32 is the low lanes' sum as one float, the merge
  forms write one half and keep the other (Ryujinx `GetHalfPacked`).
- **LDL, STL**: local memory at Ra plus Imm24 of the access size
  (Ryujinx `EmitLdl`, `EmitStl`).

The known answers are `gpus/sm86/tests/kat/maxwell.rs` (each Maxwell word
lowered and run by the SPIR-V interpreter against a reference written from
the definitions above) and the lowering texts in `tests/lowering.rs` and
`tests/flow.rs`.
