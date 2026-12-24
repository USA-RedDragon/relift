# gpus/nv40

The PS3 RSX's shader microcode, NVIDIA NV40-family vertex programs (VP)
and fragment programs (FP) (`relift-gpu-nv40`):

- `vp`: the 128-bit VP instruction (vector and scalar unit in one
  instruction, three shared sources with swizzle, negate and abs, one
  input and one constant index, address-register indexing of the 468
  constants, two condition registers, conditional writes, BRI/BRB/CAL/RET),
  decoder, encoder and listing.
- `fp`: the 128-bit FP instruction (halfword-swapped words, a constant slot
  after an instruction that reads one, R and H registers, precision,
  saturation, scale, texture unit, condition register, end bit, flow
  control: IFE, LOOP, REP, BRK, CAL, RET), decoder, encoder and listing.
- `cgbin`: the RSXS container (`.vpo`, `.fpo`) PSL1GHT's rsx-cgc writes,
  so programs found in an ELF's data can be translated at build time.
- `translate`: SPIR-V 1.5 for Vulkan (vertex and fragment entry points),
  and a known-answer form (a compute entry point whose inputs and outputs
  are one storage buffer) that `relift-gpu-spvi` runs in the tests.

```rust
let p = relift_gpu_nv40::decode(&vpo_bytes)?;
let listing = relift_gpu_nv40::disasm(&p);
let spirv = relift_gpu_nv40::translate(&p, &relift_gpu_nv40::Options::default())?;
```

A program that uses an instruction not lowered yet fails with
`Error::Unsupported { unit, pc, op }`; the caller must report it as a stop.

## Interface of the translation

| What | SPIR-V |
| --- | --- |
| VP input `v[n]` | input, location n |
| VP output `o[0]` | `Position` |
| VP output `o[n]` | output, location n (COL0 1, COL1 2, BFC0 3, BFC1 4, FOG 5, PSIZ 6, TEXn 7+n) |
| VP constants `c[0..467]` | uniform block, set 0 binding 0, vec4 each |
| FP input COL0, COL1, FOGC, TEXn (n < 8), TEX8, TEX9 | locations 1, 2, 5, 7+n, 15, 6 |
| FP input WPOS, FACE | `FragCoord`, `FrontFacing` as +1 / -1 |
| FP constants | uniform block, set 0 binding 1, one vec4 per 16-byte microcode slot (the runtime copies the patched slots), or literals (`fp_inline_constants`) |
| FP texture unit n | combined image sampler, set 1 binding n (2D) |
| FP outputs | R0 (H0 with `fp_color_h0`) colour 0, R2..R4 colours 1..3, R1.z depth |

## Exactness

| Rule | Implemented as | Source |
| --- | --- | --- |
| VP MUL, MAD, DP3, DP4, DPH, DST, LIT: 0 * x = +0 for every x, infinity and NaN included | select on either factor equal to 0 | documented: NV_vertex_program, "Vertex Program Floating Point Requirements" (0.0 times anything is 0.0) |
| FP MUL by 0 of infinity | IEEE (NaN) | inferred |
| MIN, MAX with one NaN operand | the other operand (NMin/NMax) | inferred |
| RCP of +-0 | +-infinity | documented for VP RCP (NV_vertex_program: 1/0 is infinity); FP inferred |
| RCC | RCP with the magnitude clamped to [2^-64, 2^64] | NV_vertex_program1_1 (clamp bounds from memory; inferred exact bits) |
| RSQ, LG2, LOG | of \|x\|; RSQ(0) = +infinity, LG2(0) = -infinity | documented for RSQ and LOG (NV_vertex_program takes the absolute value); LG2 inferred |
| EX2, EXP, LOG | EXP = (2^floor(x), x - floor(x), 2^x, 1); LOG = (floor(log2 \|x\|), \|x\| / 2^that, log2 \|x\|, 1) | NV_vertex_program |
| LIT | (1, max(x,0), x > 0 ? max(y,0)^w : 0, 1), w clamped to +-127.9961 | NV_vertex_program |
| Saturation | clamp to [0, 1], NaN to 0 | clamp documented (\_SAT); NaN to 0 inferred |
| H (fp16) precision | results and H-register writes rounded to fp16: nearest even, overflow to infinity, fp16 subnormals kept | inferred |
| H aliasing | H(2n) = R(n).xy, H(2n+1) = R(n).zw, two fp16 per 32-bit component, even component in the low half | aliasing documented (PSL1GHT rsx_fp_sched.c register keys); half order inferred |
| X (fixed s1.10) precision | clamp to [-2, 2 - 2^-10], nearest 2^-10 | Mesa nvfx_shader.h names the format; range and rounding inferred |
| Dot products | products then adds in component order, each rounded | inferred |
| Condition tests | LT, EQ, LE, GT, GE false on NaN; NE true | inferred from IEEE comparisons |
| Branch conditions (VP BRI, CAL, RET; FP IFE, BRK) | taken when the test holds for any component | inferred |
| FP REP and LOOP count | the body runs `count` times (0: not at all) | inferred |

The transcendental functions (EX2, LG2, SIN, COS, RSQ) use the host's
GLSL.std.450 functions, so they are as exact as the host GPU's.

## Coverage

VP vector unit: NOP MOV MUL ADD MAD DP3 DPH DP4 DST MIN MAX SLT SGE ARL FRC
FLR SEQ SFL SGT SLE SNE STR SSG ARR are translated; ARA and TXL stop with
`Unsupported`. VP scalar unit: NOP MOV RCP RCC RSQ EXP LOG LIT BRI CAL RET
LG2 EX2 SIN COS are translated; BRB, PUSHA and POPA stop.

FP: NOP MOV MUL ADD MAD DP3 DP4 DP2 DP2A DST MIN MAX SLT SGE SLE SGT SNE
SEQ SFL STR FRC FLR KIL TEX TXP TXL TXB TXD RCP RSQ EX2 LG2 LIT LRP POW
SIN COS DIV DIVSQ NRM DDX DDY FENCT FENCB and the flow control
instructions IFE (a selection), LOOP and REP (a loop of `count`
iterations) and BRK (a break out of the innermost loop) are translated;
the pack and unpack ops (PK2 UP2 PK4 UP4 PKB UPB PK16 UP16), REFL, LIF,
BEM, CAL and RET are decoded and listed and stop translation with
`Unsupported`; so does an input indexed by the loop counter (LOOP's start
and step are decoded but not used).

## Tests

- `tests/kat.rs`: known answers, hand-assembled programs run on
  relift-gpu-spvi; every module is checked with `spirv-val` when it is
  installed.
- `tests/samples.rs`: the ten programs of PSL1GHT's rsxtest samples
  (`tests/fixtures`, built by rsx-cgc from the samples' MIT Cg sources at
  PSL1GHT a443fc58b95e; notice in `tests/fixtures/LICENSE-PSL1GHT`):
  each decodes, re-encodes to its own words, lists as its committed
  listing and translates in both forms. `RELIFT_NV40_BLESS=1` rewrites the
  listings, `RELIFT_NV40_COVERAGE=1` prints the opcodes they use.

## Sources

- PSL1GHT (MIT), `common/librsxcgc/common/rsx_vp_ucode.c`,
  `rsx_vp_ucode.h`, `rsx_fp_ucode.h`, `rsx_vp_hal.h` and
  `ppu/include/rsx/rsx_shader_program.h`: field layouts, opcode numbers,
  the container. The tables here are written from them, not copied.
- Mesa (MIT), `src/gallium/drivers/nouveau/nv30/nvfx_shader.h` and
  `nv40_vertprog.h`: the same fields as nouveau names them.
- NVIDIA, NV_vertex_program, NV_vertex_program1_1 and NV_vertex_program2
  OpenGL extension specifications: instruction semantics and the floating
  point rules above.