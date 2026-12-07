# gpus/r700

AMD R600/R700 shader microcode as the Wii U GPU (Latte, an R7xx part) runs
it (`relift-gpu-r700`):

- `isa`: the opcode tables (CF, CF ALU, ALU OP2/OP3 with each
  instruction's unit and source count, VTX, TEX, vertex data formats, ALU
  source selects).
- `decode`: CF programs, ALU clauses split into instruction groups with
  their literal constants and unit assignment, and fetch clauses.
- `disasm`: a listing in the spelling of the GX2 shader assembler's
  sources (wut's `.vsh`/`.psh` samples).
- `gfd`: GFD (`.gsh`, Gfx2) files and their `GX2VertexShader` and
  `GX2PixelShader` headers.
- `translate`: SPIR-V 1.5 for Vulkan, plus a known-answer form (a compute
  entry point whose inputs and outputs are one storage buffer) that
  `relift-gpu-spvi` runs in the tests.

```sh
cargo run -p relift-gpu-r700 --example r700dis -- file.gsh [out-dir]
RELIFT_WUT_SAMPLES=<wiiu-examples>/graphics/gx2 cargo test -p relift-gpu-r700
```

## Sources

- AMD, "R700-Family Instruction Set Architecture", March 2009
  (<https://www.x.org/docs/AMD/old/R700-Family_Instruction_Set_Architecture.pdf>).
  Field layouts are §10 (CF_WORD0/1, CF_ALU_WORD0/1,
  CF_ALLOC_EXPORT_WORD0/1_{BUF,SWIZ}, ALU_WORD0, ALU_WORD1_OP2/OP3,
  VTX_WORD0..2, TEX_WORD0..2); group and unit rules are §4.3, §4.4, §4.6
  and §4.7; outputs §4.9; arithmetic the instruction pages of §9.2.
  Section numbers in the sources are this document's.
- The GFD container and GX2 shader structures: wut's `libgfd` and
  `include/gx2/shaders.h` (zlib licence; layouts only, no code).
- SPI_PS_INPUT_CNTL fields: AMD's R6xx/R7xx 3D register guide (as
  `gpus/latte` tabulates it).
- Behaviour where the document is silent is checked against Cemu runs only
  (no emulator source is used).

Two places where the document disagrees with itself, and the choice made:

- §4.7.1 gives `ALU_SRC_KCACHE1_BASE = 144`; the §10.2 microcode table
  gives kcache bank 1 as selects 160..191 and §4.6.4 locks 32-constant
  windows. The table is followed.
- §4.4's assignment pseudo-code sends an ambiguous LAST instruction to
  ALU.Trans; its footnote says the default
  (`CONFIG.ALU_INST_PREFER_VECTOR` = 0) gives it to the vector unit. The
  footnote is followed (the samples' listings agree: a group's last
  instruction writing `.w` runs on ALU.W).

## Listing

Matches the wut samples' sources line for line, except that `PV` carries
the number of the group it comes from (`PV1` read in group 2), as AMD's own
listings write it; the samples' hand-written sources write `PV0`
throughout. Exports always print their swizzle (`R1.xyzw`).

## Translation rules

Registers are untyped 32-bit words; each operation bit-casts. An ALU group
reads every source before it writes (§4.3) and its results become PV/PS
(§4.6.2). Source modifiers work on the bits: abs clears the sign, then
negate flips it (§4.7.2), so they are exact for every value.

| Instruction | Rule | Source |
|---|---|---|
| MUL, MULADD*, DOT4 | a zero factor gives +0 whatever the other factor (inf, NaN) | §9.2 MUL "zero times anything equals zero" |
| MUL_IEEE, MULADD_IEEE*, DOT4_IEEE | IEEE products | §9.2 |
| MULADD* | multiply and add each rounded (no fusion: `NoContraction`) | §9.2 `dst = src0 * src1 + src2` |
| DOT4 | `w*w + z*z + y*y + x*x`, added in that order; all four slots get the value | §9.2 DOT4 |
| MAX, MIN | `src0 >= src1 ? src0 : src1`, `src0 < src1 ? src0 : src1` (NaN picks by position) | §9.2 |
| MAX_DX10, MIN_DX10 | the non-NaN operand | §9.2 "DirectX 10 method" |
| SETcc | 1.0/0.0; `_DX10`, `_INT`, `_UINT` give 0xFFFFFFFF/0; SETNE is unordered | §9.2 |
| CNDcc, CNDcc_INT | compare src0 with zero, select src1 or src2 | §9.2 |
| FRACT | `src0 - FLOOR(src0)` | §9.2 |
| RECIP_*, RECIPSQRT_*, SQRT_IEEE, LOG_* | `src0 == 1.0` gives 1.0 (LOG 0.0); `_CLAMPED` maps ±inf to ±MAX_FLOAT, `_FF` to ±0 | §9.2 |
| EXP_IEEE | `src0 == 0.0` gives 1.0 | §9.2 |
| FLT_TO_INT, FLT_TO_UINT | truncate; NaN gives 0 and out-of-range values saturate (relift's choice: the page only says "the low-order bits are used") | §9.2, relift FP IR |
| shifts | count's low five bits | relift's choice |
| OMOD, CLAMP | float results only: scale, then clamp to [0, 1] with NaN to 0 | §4.9.1 |
| GPR writes | dropped outside the declared GPRs and the clause temporaries; ALU.Trans wins an element a vector unit also writes | §4.9.2 |
| KILL* | ends the pixel when the test passes (non-pixel programs ignore it) | §9.2 KILLE |

Interface (see `translate.rs`): vertex `R0 = (VertexIndex, 0, 0,
InstanceIndex)`, `CALL_FS` loads GPR `k + 1` from the input at location
`SQ_VTX_SEMANTIC[k]`, `POS0` is Position, parameter `p` goes to location
`SPI_VS_OUT_ID` semantic; pixel input `i` comes from location
`SPI_PS_INPUT_CNTL_i.SEMANTIC` into GPR `i` (flat, linear and centroid from
its bits), `PIXn` is colour output `n`, `PIX61` FragDepth. The constant
file is set 0 binding 0; kcache bank `b` is set 0 binding `1 + b`.

## Fetch shaders

`Options::fetch` holds the fetch shader GX2 built
(`decode::decode_fetch_shader`, which ends at its RETURN); `CALL_FS` then
runs its vertex fetches (§10.3) instead of reading plain inputs. Each
fetch reads attribute buffer `BUFFER_ID - 160` as a storage buffer of
little-endian words (the guest memory's bytes as they are, binding 32 +
slot), at `(index + base) * stride + OFFSET`, where the index is the
source GPR element, `base` is SQ_VTX_BASE_VTX_LOC (vertex data) or
SQ_VTX_START_INST_LOC (instance data), and the stride and size come from
the resource's SQ_VTX_CONSTANT words (binding 30). Then:

- ENDIAN_SWAP 8IN16 / 8IN32 / 8IN64 per word;
- 32-bit floats as bits; halves converted exactly (denormals included);
- INT keeps the field (sign-extended when FORMAT_COMP is signed), SCALED
  converts it, NORM uses a table of the single nearest `v / (2^n - 1)` or
  `max(v / (2^(n-1) - 1), -1)` for fields up to 10 bits;
- missing components read (0, 0, 0, 1), with an integer 1 for INT;
- DST_SEL picks components, 0, 1, or leaves the element (MASK).

A semantic fetch writes GPR `k + 1` for every `SQ_VTX_SEMANTIC_k` naming
its semantic. A fetch any byte of which lies past the buffer's size reads
zero words (relift's choice: the document does not say; the R6xx register
guide's CLAMP_X field is for the index, and GX2 never sets it).

`Options::locations` links a vertex and a pixel program by semantic: an
output whose semantic is not listed is not written and a pixel input whose
semantic is not listed reads its DEFAULT_VAL ((0,0,0,0), (0,0,0,1),
(1,1,1,0), (1,1,1,1)).

## Gaps

- Flow control: only straight-line programs translate (NOP, CALL_FS, ALU,
  EXP/EXP_DONE). PUSH/POP/JUMP/ELSE, loops, CALL/RETURN, the ALU clause
  stack forms, predication (PRED_SET*, PRED_SEL) and the per-pixel
  active/valid masks (§3.6, §3.7, §4.10) stop with an error.
- TEX clauses decode and list but do not translate. VTX clauses
  translate only inside a fetch shader (below).
- Relative addressing (AR, aL), MOVA*, CUBE, MUL_LIT, 64-bit
  instructions, RECIP_INT/UINT, memory exports, POS1..3 and the indexed
  export forms stop with an error.
- 32-bit denormals: the document gives no rule; the module requests no
  float-controls mode, so the host decides. Needs a Cemu or hardware
  answer.
- RECIP_IEEE, RECIPSQRT_IEEE, SQRT_IEEE, EXP_IEEE, LOG_IEEE, SIN and COS
  are "Approximate…" in the document; they use the host's operations
  (Vulkan's precision bounds), not bit-exact hardware results.
- The RECIP_* forms are checked by spirv-val only: the interpreter has no
  OpFDiv.
- Parameter locations are the semantic bytes (0..254); a linker that packs
  them under the device's location limit is the runtime's job, as are
  DEFAULT_VAL for unexported semantics, clip-space conventions and
  integer render targets.
