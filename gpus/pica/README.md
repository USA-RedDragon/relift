# gpus/pica

The Nintendo 3DS GPU (DMP PICA200) as relift translates it ahead of time
(`relift-gpu-pica`): the shader units, the fixed-function fragment stage
and the texture formats.

- `isa`: the opcode table (formats 1, 1i, 1u, 1c, 2, 3, 4, 5, 5i and the
  operand-free ones), register spaces, operand descriptors, comparison
  operators and conditions.
- `decode`: instruction words into operations with their sources in the
  operation's order, whatever bits the encoding put them in.
- `disasm`: a listing in picasso's spelling, and `source`, which rebuilds a
  whole SHBIN as picasso source (procedures, labels, `.else`/`.end` blocks
  and the DVLE's `.in`/`.out`/`.setf`/`.seti`/`.setb`/`.gsh` settings).
- `shbin`: SHBIN files: the DVLB header, the DVLP (program words and
  operand descriptors) and each DVLE (entry point, constants, labels,
  output map, uniforms, geometry shader mode), plus the GPUREG_SH_OUTMAP
  words libctru derives from the output table.
- `f24`: the 24-bit float format and relift's reference arithmetic.
- `translate`: SPIR-V 1.5 for Vulkan (a vertex shader), plus a known-answer
  form (a compute entry point whose inputs and outputs are one storage
  buffer) that `relift-gpu-spvi` runs in the tests.
- `regs`: the internal registers of texturing and the fragment stage as
  command lists write them (byte masks, consecutive mode, the fog,
  lighting and procedural-texture table FIFOs), decoded into `FragState`:
  the six combiners, the combiner buffer, fog, alpha test, texture units
  0-2 and `GPUREG_TEXUNIT_CONFIG`, and the fragment lighting registers
  (eight lights, CONFIG0/1, table inputs, scales, permutation, the 24
  tables).
- `frag`: the fragment stage as SPIR-V, made per `Config` (the fields that
  change the code; `Config::key` is its 64-bit FNV-1a) with the values as
  data (`frag::data`, as `gpus/flipper` keeps its TEV registers): a Vulkan
  fragment shader and a known-answer compute form, plus `frag::eval`, the
  same arithmetic in Rust.
- `texture`: the 14 texture formats decoded to RGBA8 and (all but ETC1 and
  ETC1A4) encoded from it, and `tile_etc1`, which lays out standard ETC1
  blocks as the PICA200 stores them.

```sh
cargo run -p relift-gpu-pica --example picadis -- file.shbin [--source]
cargo test -p relift-gpu-pica
```

The picasso tests need devkitPro's `picasso` (`$RELIFT_PICASSO`,
`$DEVKITPRO/tools/bin/picasso` or `/opt/devkitpro/tools/bin/picasso`);
without it they pass without checking. They assemble the `.v.pica` sources
in `tests/fixtures` (no binaries are committed), parse and list the result,
rebuild the source with `source`, assemble that with `picasso -n` and
require the same program words (descriptor field aside), listing, entry
point, input mask, outputs, output map and constants. Every operation of
the opcode table occurs in some fixture.

## Why tables and not a generated model

relift generates CPU front ends from Sail. A GPU shader ISA is not a CPU,
and no Sail or other formal model of the PICA200 exists: its definition is
3dbrew's reverse-engineered page, about forty operations in ten fixed
formats. As with `gpus/r700`, the tables are written by hand in Rust from
that page and checked against picasso's encoder and the tests.

## Sources

- 3dbrew, "GPU/Shader Instruction Set" (formats, opcodes, operand
  descriptors, relative addressing, comparison operators, conditions,
  registers, "Floating-Point Behavior", "Control Flow") and "SHBIN".
- devkitPro picasso (MIT): its manual and the encoders in
  `picasso_assembler.cpp` for field positions, operand order of the
  inverted forms, condition bits and the DVLB layout its frontend writes;
  studied, not copied.
- libctru `shbin.h` and `DVLE_GenerateOutmap` (zlib): the SHBIN structure
  names and the output-map component ids; layouts only.
- 3dbrew "GPU/Internal Registers" (command headers, parameter masks, the
  texturing, texture combiner, fog, framebuffer and fragment lighting
  registers) and "CGFX" (8x8 tiles, ETC1 byte order); libctru
  `gpu/enums.h` and citro3d `texenv.h` (zlib) for names and field layouts.
- The Khronos Data Format Specification (ETC1) for the test's reference
  decoder.
- No emulator source is used.

## Registers in the translation

Every register component is a `u32` function variable holding the f32 bit
pattern of an f24 value: every f24 value, subnormals included, is an f32
normal or zero, so a register is the f32 of its value. All arithmetic is
done on those bits with integer code (or with an f32 operation whose
result is then rounded to f24), so it does not depend on the host's float
controls. `f24.rs` holds the same rules for the tests.

Inputs (`v0..v15`) are rounded to the nearest f24 as they are loaded. The
vertex form reads attribute `n` from location `n`, the uniforms from set 0
binding 0 (`c0..c95`, then `i0..i3` as bytes, then the `b` bits), and
writes each DVLE output entry's components, in mask order, to a `vec4` at
location = the output type (position to `Position`; dummy outputs at
16 + register). The KAT buffer layout is in `translate::KAT_BINDING`.

## Arithmetic rules

"Documented" means 3dbrew's page states it (most from its hardware test
table); "assumed" means relift chose it where the page is silent.

| Rule | Status |
|---|---|
| f24 is 1.7.16, bias 63; registers have ±inf and NaN, no -0 | documented |
| Arithmetic flushes input and output subnormals to +0 (`mul(s, 2) = 0`, `mul(n, 0.5) = 0`) | documented |
| 0 × anything but NaN is +0 in MUL, MAD, DP3, DP4, DPH, DST (`inf * 0 = 0`, `NaN * 0 = NaN`) | documented |
| `+inf - +inf = NaN` | documented |
| A negated zero is +0 (so `rcp(-0) = rsq(-0) = +inf`) | documented |
| RCP: `rcp(0) = +inf`, `rcp(+inf) = 0`, `rcp(NaN) = NaN` | documented |
| RCP: `rcp(-inf) = +0` | assumed (follows from `rsq(rcp(-inf)) = +inf`) |
| RSQ: `rsq(-2) = NaN`, `rsq(+inf) = 0`, `rsq(-inf) = NaN`, `rsq(NaN) = NaN` | documented |
| MAX `a > b ? a : b`, MIN `a < b ? a : b` (NaN picks by position: `max(0, NaN) = NaN`, `max(NaN, 0) = 0`), no flush | documented |
| CMP does not flush (`cmp(s, 0)` is false for EQ) | documented |
| CMP LG = ordered and unequal, OR = ordered; NE unordered | documented (LG, OR); assumed (NE true for NaN) |
| MAD is not fused: the product is rounded, then the sum | documented |
| `1.0` halved 63 times compares equal to zero | documented (tested) |
| Results round to the nearest f24, ties to even | assumed |
| Results past the largest f24 become ±inf | assumed |
| A NaN result is `0x7fc00000` (no payload is kept) | assumed |
| DP3/DP4/DPH add `x + y + z (+ w)` left to right, each step rounded | assumed |
| RCP, RSQ, EX2, LG2: the host's f32 operation, then rounded to f24 | assumed (the hardware's error bound is unknown) |
| EX2 of -inf is 0, of large values inf; LG2(0) = -inf, LG2(<0) = NaN, LG2(+inf) = +inf | assumed (IEEE-style) |
| SGE/SLT with a NaN operand give 0.0 (ordered compares) | assumed |
| FLR of NaN is NaN; FLR flushes its input | assumed |
| MOV copies bits (no flush) | assumed |
| MOVA truncates toward zero; NaN gives 0 | documented (truncation); assumed (NaN) |
| LITP: `(max(x, 0), clamp(y, ±127.9961), 0, max(w, 0))`, cmp.x = x ≥ 0, cmp.y = w ≥ 0 | documented (127.9961 read as `128 - 2^-8`, the f24 value) |
| Relative constant reads: offsets outside -128..127 are not applied, the index is masked by 0x7f, past c95 reads (1, 1, 1, 1) | documented |
| Relative addressing of v and r registers is ignored | documented |
| aL wraps at 8 bits | assumed (the integer uniforms are bytes) |
| CMP ignores the destination mask | assumed (the page says it is unknown) |

## Flow control

The program is a dispatch loop over its blocks (`switch` on the program
counter). The CALL (4), IF (8) and LOOP (4) stacks are ring buffers whose
overflow drops the oldest entry. After each instruction the incremented
counter is checked against each stack's top; LOOP wins over IF over CALL
over a jump, and a jump only takes effect when no stack popped. LOOP and
IF pop at most once per instruction; the CALL stack pops on while its
returned address matches, and a fourth pop in a row does not update the
address (all documented). A CALL as the last word of a called block is
therefore dropped (its block pops at the same step), which is why picasso
pads such blocks with a NOP. LOOP runs `INT.x + 1` times with
`aL = INT.y`, adding `INT.z` after each iteration. BREAK pops the loop and
continues after it; BREAK with an empty loop stack hangs the hardware and
ends the invocation here. JMPU with NUM bit 0 inverts its test. A program
counter outside the program ends the invocation (relift's choice), as
does a step limit (`Options::max_steps`).

## Texture formats

All formats are 8x8 tiles in rows, texels in Z order inside a tile (x in
bits 0, 2, 4 of the index, y in 1, 3, 5); the decoded image keeps memory
row order (row 0 is what the sampler reads at t = 0). Multi-byte texels
are little-endian words.

| Format | Texel | Status |
|---|---|---|
| RGBA8 | word R:31-24 G:23-16 B:15-8 A:7-0 (bytes A, B, G, R) | documented (libctru names, CGFX) |
| RGB8 | bytes B, G, R | documented |
| RGBA5551, RGB565, RGBA4 | 16-bit word, red in the high bits, alpha (where present) low | documented |
| IA8 | bytes A, I | assumed (word I:15-8, A:7-0) |
| HILO8 | bytes LO, HI to (HI, LO, 0, 255) | assumed |
| I8, IA4 (I high nibble), I4 | intensity to R, G and B, A = 255 where absent | documented layout; RGB = I assumed |
| A8, A4 | (0, 0, 0, A) | assumed (RGB 0) |
| I4, A4 | two texels a byte, the even texel in the low nibble | assumed |
| ETC1 | four 4x4 blocks a tile in Z order, each a little-endian `u64` (the standard block's bytes reversed) | documented (3dbrew CGFX: "stored in little endian", 8x8 tiles) |
| ETC1A4 | per block a little-endian `u64` of alphas, texel (x, y) at nibble `x * 4 + y`, then the colour block | assumed |
| n-bit to 8-bit | bit replication (5 bits: `(v << 3) + (v >> 2)`) | assumed |

ETC1 colour blocks are decoded by `texture2ddecoder` (MIT OR Apache-2.0):
its `decode_etc1_block` reads the standard big-endian block, so the
PICA200's block is byte-reversed first. What reads as "swapped halves" is
that reversal: the stored little-endian `u64` is the standard block's
64-bit value, colour word (bytes 0-3 of the standard block) in the high 32
bits, so in memory the index word comes first. The test
checks the crate against an ETC1 decoder written from the Khronos Data
Format Specification on 20000 random blocks, a hand-built block, and the
tiling of a 16x16 texture. Encoding ETC1 is not provided (`tile_etc1`
lays out blocks some compressor made).

## Fragment stage

Colours are 8-bit integers. An operation's result is computed as an
integer in 8-bit units, multiplied by its scale, then clamped to 0..255.
Six stages run in order; `GPUREG_TEXENV_UPDATE_BUFFER` bit 8 + i (RGB) and
12 + i (alpha) make stage i (0..3) write its output to the combiner
buffer, which starts as `GPUREG_TEXENV_BUFFER_COLOR`; stage i + 1 reads the
buffer as stages 0..i left it (stage 5 sees stage 3's). Fog follows the
last stage, then the alpha test.

| Rule | Status |
|---|---|
| Sources, operands, operations, scales and field layouts | documented (3dbrew, citro3d `texenv.h`) |
| Stage 0: Previous gives the stage's third source (zero when that is Previous), Previous buffer gives zero | documented ("source 3" read as the third source slot) |
| Source ids 7..12 read zero | assumed |
| RGB operands 6, 7, 10, 11, 14, 15: bits 3-2 pick the channel (0 colour/alpha by bit 1), bit 0 inverts | assumed |
| MODULATE `(a b + 127) / 255`, i.e. `a b / 255` rounded to nearest | assumed |
| ADD `a + b`; SUBTRACT `a - b`; ADD_SIGNED `a + b - 128` | assumed (0.5 as 128) |
| INTERPOLATE `(a c + b (255 - c) + 127) / 255` | assumed |
| MULTIPLY_ADD `(a b + 127) / 255 + c` (product rounded first) | assumed |
| ADD_MULTIPLY `(min(a + b, 255) c + 127) / 255` | assumed |
| DOT3 `sum((2a - 255)(2b - 255)) / 255` rounded (4 (a - ½)·(b - ½) in 8-bit units), to R, G and B; DOT3_RGBA also to alpha | assumed |
| An alpha combiner with operation 6 or 7 takes the one-channel dot | assumed |
| Operations 10..15 act as REPLACE; scale 3 acts as 1x | assumed |
| Scale before the clamp (`ADD` 100 + 100 at 2x is 255) | assumed |
| Linear fog `f = clamp(slope depth + offset, 0, 1)`, Z flip uses `1 - depth`, RGB = f C + (1 - f) fog colour, alpha kept | documented |
| Table fog: index `floor(clamp(depth, 0, 1) 128)` (at most 127), `f = (value + difference frac) / 2048` | assumed (the page gives the entry format only) |
| The fog factor is quantized to `round(f 255)`, and RGB = `(f C + (255 - f) F + 127) / 255` | assumed (the page: "about 8 bits") |
| Fog modes 2, 3, 4, 6 act as off | assumed |
| Alpha test compares the alpha after fog with the 8-bit reference | documented (functions); order assumed |
| The fragment form converts float inputs and texels with `round(clamp(x, 0, 1) 255)` and writes `c / 255` | relift's choice |

The fragment form reads the vertex shader's colour at location 2 and
texture coordinates 0, 1, 2 at locations 3, 5, 6 (the output types of
`translate`), texture unit n at set 0 binding 1 + n (2D only), the data at
binding 0, and takes the fog depth from `FragCoord.z` (the runtime sets the
depth map in its viewport). The fragment primary and secondary colours are
zero without lighting. The KAT layout is in `frag::KAT_BINDING`.

## Gaps

- Geometry shaders: EMIT and SETEMIT decode and list; translation stops
  with `Error::Unsupported` (census: 37 of 39 operations).
- The arithmetic marked assumed above needs hardware or Azahar runs (used
  as an unmodified binary oracle only); none were available to this crate.
- RCP/RSQ/EX2/LG2 are not bit-exact to the hardware: their precision is
  not documented.
- Writing the same output component twice (reported to hang the GPU) is
  not detected.
- DVOJ (unlinked object) files are not parsed.
- Fragment lighting: its registers and tables are decoded (`regs::Lighting`),
  but no SPIR-V is made: a fragment form whose combiners read the fragment
  primary or secondary colour with lighting on is refused. The lighting
  equations are a later chunk.
- Gas (fog mode 7), the procedural texture (texture 3), shadow textures and
  cube maps (unit 0 types 1-4) are refused by the fragment form; texture
  filtering, wrap, border colour and LOD are the sampler the runtime binds.
- The combiner and fog rounding marked assumed above needs hardware or an
  unmodified-binary oracle run.
- Blending, logic ops, stencil and depth tests (GPUREG_COLOR_OPERATION and
  on) and framebuffer formats are not modeled.
- Uniform and attribute layout in the vertex form is a plain convention;
  linking to the fragment stage, attribute formats and the fixed-function
  output map registers are the runtime's job.
