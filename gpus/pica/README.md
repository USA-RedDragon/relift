# gpus/pica

The Nintendo 3DS GPU (DMP PICA200) as relift translates it ahead of time
(`relift-gpu-pica`): the shader units, the fixed-function fragment stage
with fragment lighting, the output merger, and the texture and
framebuffer formats.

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
- `translate`: SPIR-V 1.5 for Vulkan in four forms (`translate::Form`): a
  vertex shader, a known-answer form (a compute entry point whose inputs
  and outputs are one storage buffer) that `relift-gpu-spvi` runs in the
  tests, and the two compute passes of the geometry stage (the vertex
  program over a vertex buffer, the geometry program over its records; see
  "Geometry shaders").
- `regs`: the internal registers of texturing and the fragment stage as
  command lists write them (byte masks, consecutive mode, the fog,
  lighting and procedural-texture table FIFOs), decoded into `FragState`:
  the six combiners, the combiner buffer, fog, alpha test, texture units
  textures 0-2 and `GPUREG_TEXUNIT_CONFIG`, the fragment lighting
  registers (eight lights, CONFIG0/1, table inputs, scales, permutation, the 24
  tables) and the procedural texture (`GPUREG_TEXUNIT3_PROCTEX0..5`, the
  noise, map, colour and colour-difference tables).
- `frag`: the fragment stage as SPIR-V, made per `Config` (the fields that
  change the code; `Config::key` is its 64-bit FNV-1a) with the values as
  data (`frag::data`, as `gpus/flipper` keeps its TEV registers): a Vulkan
  fragment shader and a known-answer compute form, plus `frag::eval`, the
  same arithmetic in Rust. With lighting on, the fragment primary and
  secondary colours come from `light`.
- `light`: fragment lighting: `LightConfig` (the code-shaping part of the
  lighting registers, part of `frag::Config`), its data and tables, and the
  equations written once over an arithmetic trait that `frag` implements
  as SPIR-V and `frag::eval` as f32.
- `proctex`: the procedural texture (texture unit 3): `ProcTexConfig`
  (part of `frag::Config`), its parameters and five tables as data, and
  the steps written once over the same arithmetic, with `proctex::texel`
  the Rust reference.
- `merger`: the output merger (`GPUREG_COLOR_OPERATION` to
  `GPUREG_FRAMEBUFFER_DIM`) decoded into `Merger`, mapped to Vulkan pipeline
  state (`merger::vulkan`), and `merger::merge`, a reference in Rust.
- `framebuffer`: the colour (RGBA8, RGB8, RGBA5551, RGB565, RGBA4) and
  depth (D16, D24, D24S8) formats, their pixels and the 8x8 tiling.
- `texture`: the 14 texture formats decoded to RGBA8 and (all but ETC1 and
  ETC1A4) encoded from it, and `tile_etc1`, which lays out standard ETC1
  blocks as the PICA200 stores them.

- `cmd`: the command processor. It walks a command list (headers,
  consecutive writes, byte masks), keeps the registers and the vertex
  shader unit's memories (program words, operand descriptors, float
  uniforms in f24 and f32 upload modes, integer and bool uniforms, fixed
  attributes), and at `GPUREG_DRAWARRAYS`, `GPUREG_DRAWELEMENTS` or the
  vertices of immediate mode (`GPUREG_FIXEDATTRIB_INDEX` 0xF) builds a
  `Draw`: the vertex shader translated from the uploaded program with the
  output map registers as its output table (cached by a hash of program,
  descriptors, entry point and map), the fragment stage (cached by
  `frag::Config::key`), the vertices read through the twelve attribute
  loaders and the permutation and expanded to a triangle list (strips keep
  their winding), the uniforms, `frag::data`, textures 0-2 decoded to RGBA8
  (cached by address, format, size and the bytes' hash), the merger's
  Vulkan state, viewport, scissor, culling and the render targets.
  With `GPUREG_GEOSTAGE_CONFIG` = 2 the draw carries a `cmd::Geometry`:
  the geometry unit's program translated in the geometry form (cached like
  the vertex program, by a hash of the geometry unit's words, descriptors,
  entry point and output map), the vertex program's compute form, the
  geometry unit's uniforms and the input table; the geometry primitive
  mode without a geometry shader draws a triangle list (citro3d's indexed
  draws use it).

`gpus/picac` puts `cmd` behind a C ABI (`include/rlpc.h`), the static
library the runtime's 3DS layer links (`runtime/guests/3ds/pica.c` draws
with Vulkan). It follows `gpus/flipperc`: the GameCube's GX stream is
also decoded in-process by a Rust library that hands draws with their
SPIR-V to the runtime's renderer. The ahead-of-time table path
(`gpus/table`, `gpus/xlate`) fits programs a game binary carries as
blobs that can be found before it runs; a PICA200 program reaches the GPU
only as words a command list uploads, often assembled at run time from
several SHBIN entry points, so it is translated when it is first drawn
and kept by its hash (translation is the CPU's only work; the program
runs on the host GPU). A table can be added later from recorded hashes.

The vertex form adds the depth map: `UNIFORM_DEPTH` holds
`GPUREG_DEPTHMAP_SCALE`, `GPUREG_DEPTHMAP_OFFSET` and W buffering, and
the translation writes `Position.z = scale z + offset w` (times w with W
buffering) so that Vulkan's `z / w` is the PICA200's depth.

```sh
cargo run -p relift-gpu-pica --example picadis -- file.shbin [--source]
cargo test -p relift-gpu-pica
```

The picasso tests need devkitPro's `picasso` (`$RELIFT_PICASSO`,
`$DEVKITPRO/tools/bin/picasso` or `/opt/devkitpro/tools/bin/picasso`);
without it they fail with the paths searched. They assemble the `.v.pica` sources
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
- libctru `shaderProgram.c` and citro3d (zlib): how the geometry stage's
  registers are written (`shaderProgramConfigure`); field layouts only.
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
binding 6 (`c0..c95`, `i0..i3` as bytes, the `b` bits, the depth map), and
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
bits 0, 2, 4 of the index, y in 1, 3, 5). Multi-byte texels are
little-endian words. `texture::decode` keeps memory row order;
`texture::decode_sampled`, what a draw hands the runtime, reverses it.

Row order. The first row in memory is the one the sampler reads at t = 1
and the last at t = 0 (texel 0 is the top-left corner, s = 0, t = 1).
Not on 3dbrew in those words; it is what devkitPro's tex3ds writes: the
image's top-left pixel is texel 0 and the subtexture it records has
top = 1.0, bottom = 0.0, and citro2d and the citro3d samples draw with
those coordinates. Until patch 17 the decoded image went to Vulkan in
memory order, so every texture sampled upside down (textured_cube,
gpusprites, stereoscopic_2d).

Render targets use the same row order: the first row in memory is the top
of the window (window y = height - 1, y up) and the last is row 0. On the
top screen that row is the left column: the LCD shows framebuffer row 0
on the left, and citro3d's `Mtx_OrthoTilt` maps the screen's left edge to
clip y = +1. Until patch 19 `framebuffer::tile_color` and its siblings
stored window row 0 first, so every PICA-drawn top screen was mirrored
left to right (citro2d text read backwards); the CPU-written console was
upright because it never passes through a render target.

Cube textures (unit 0 type 1). The six faces are at ADDR1..6 in +X, -X,
+Y, -Y, +Z, -Z order, ADDR2..6 holding the low 22 bits of the address >>
3 and taking the upper six from ADDR1 (documented, 3dbrew). Faces share
size, format and levels (documented by citro3d's layout) and must be
square (relift's check; Vulkan cube images are). The direction is
texture coordinate 0's u and v with texcoord0w as the third component
(documented output semantic; the w is assumed to be the direction's z).
Face selection is by the major axis and the in-face (s, t) is
`(sc / |ma| + 1) / 2`, `(tc / |ma| + 1) / 2` with Vulkan's (and
OpenGL's) table: +X (-z, -y), -X (z, -y), +Y (x, z), -Y (x, -z), +Z
(x, -y), -Z (-x, -y) (assumed; consistent with tex3ds, which stores each
face upside down for the PICA's "inverted" vertical axis, which the row
reversal above undoes). Ties go to x, then y (assumed). Each face uses the
same row reversal as a 2D texture; the runtime uploads them as the
layers of a Vulkan cube image and samples it with the direction
(`texture::cube_face` is the reference the known-answer tests use).
Shadow 2D, projection, shadow cube and disabled (types 2-5) stop the
draw.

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

## Fragment lighting

Sources: 3dbrew "GPU/Internal Registers" (fragment lighting registers,
CONFIG0/1, the table format) and "GPU/Fragment Lighting" (the overview,
the quaternion semantics, Fresnel to the alphas, the table inputs), and
citro3d's `light.c`, `lightenv.c` and `lightlut.c` (zlib; read for the
register layouts and how tables are built). The page's full equations
point at an external paste that was offline; the equations below follow
the page's description and the public papers it cites (Kazakov and
Ohbuchi), so most of the arithmetic is assumed.

Per light (slot n of the permutation, n < NUM_LIGHTS + 1), with N and T
the quaternion's rotation of (0, 0, 1) and (1, 0, 0), V the normalized
view, L the normalized light vector (position + view for a positional
light, the stored vector for a directional one), H = normalize(L + V):

    primary   += (ambient + diffuse · max(N·L, 0) · shadow) · spot · DA
    secondary += (spec0 · D0 · G0 + spec1 · R · D1 · G1) · clamp · shadow · spot · DA

then primary starts from `GPUREG_LIGHTING_AMBIENT`; both colours become
`round(clamp(x, 0, 1) 255)` and feed combiner sources 1 and 2.

| Rule | Status |
|---|---|
| Register fields, light colours (B 0-7, G 10-17, R 20-27), float1.5.10 positions, fixed1.1.11 negated spot direction, float1.7.12 attenuation bias/scale | documented |
| Table entry: bits 0-11 value / 4096, bits 12-23 the difference to the next entry (sign bit 23, magnitude / 2048) | documented (sign as bit 23: citro3d `LightLut_FromArray`) |
| Signed input: index `floor(128 x)` in -128..127, its low byte the entry, `value + difference · (128 x - index)` | assumed: 3dbrew's "(int)(x/127.0f) & 0xFF" reads as a typo; citro3d builds entry i from f(i/128) and the forward difference, which fixes the interpolation direction |
| Absolute input (ABS bit clear): index `floor(256 |x|)` in 0..255 | assumed (the domain [0, 1] in 256 entries, as citro3d's unsigned tables) |
| DA: `DA(clamp(bias + scale · distance, 0, 1))`, unsigned index, positional lights only | documented formula; directional lights skip it (assumed) |
| Scale selector 0..3 = 1x, 2x, 4x, 8x, 6 = 0.25x, 7 = 0.5x applied to the table's output | documented |
| Inputs: N·H, V·H, N·V, L·N, -L·P (L against the stored negated direction), cos φ | documented names; cos φ as the cosine between T and H projected onto the tangent plane (0 when that projection is zero) is assumed; selectors 6, 7 act as N·H (assumed) |
| A table not in the light environment reads 1.0; with RR on and RG/RB off, RR is used for R, G and B | documented (environments 0-6 and 8; 7 and 9-15 are refused) |
| SP per light (CONFIG1 bit 8 + id clear) and only where the environment has SP; D0, D1, FR, RB, RG, RR by CONFIG1 bits 16-22 | documented |
| Fresnel selector 1/2/3 puts FR into the primary/secondary/both alphas, else alpha 1.0 | documented |
| FR uses the last light's inputs | assumed |
| Geometric factor `N·L / (L·H)²` (0 when L·H = 0) for G0/G1 | assumed (the Cook-Torrance form the page's table implies) |
| Two-sided diffuse uses |N·L| | assumed |
| Clamp highlights: specular is 0 when N·L <= 0 | assumed |
| Shadow: the texel of the shadow-map unit (CONFIG0 24-25), inverted by bit 18, multiplies diffuse (bit 16), specular (bit 17), both alphas (bit 19), lights whose CONFIG1 shadow bit is clear | documented bits; where the factor applies is assumed; the shadow texel is the bound texture's colour (shadow-map depth comparison is the sampler's job and is not modeled) |
| Bump mode 1/2: texel of unit CONFIG0 22-23 as `2 t - 1` replaces the surface-local normal (1) or tangent (2); bit 30 clear recomputes z = `sqrt(max(0, 1 - x² - y²))` | documented modes; the vector mapping is assumed; bump mode 3 is refused |
| The quaternion is normalized per fragment; interpolation is the host's (perspective-correct linear) | assumed (3dbrew: interpolation unknown) |
| All lighting arithmetic in f32; colours over 255 as f32 | relift's choice |

The fragment form reads the quaternion at location 1 and the view at
location 8 (the `shbin::Semantic` numbers) and the 24 tables from a storage
block at binding 5 (`frag::LUT_BINDING`; `frag::data` puts them after the
data). The SPIR-V and `frag::eval` run the same f32 operations in the same
order (one generic implementation), and the tests require equal outputs.

## Procedural texture

Sources: 3dbrew "GPU/Internal Registers" (`GPUREG_TEXUNIT3_PROCTEX0..5`,
`GPUREG_PROCTEX_LUT`, `GPUREG_PROCTEX_LUT_DATAi` and the five table
formats) and "GPU/Procedural Texture Generation" (the four stages: noise,
repeat, base shape G, then F and the table, from reports of a DMP
presentation), and citro3d's `proctex.c` and `proctex.h` (zlib; read for
the field layouts, how tables are built and what citro2d programs set).
No emulator source was read. The page says little is known about the
noise; the hardware's precision is not documented, so most of the
arithmetic below is assumed, and the arithmetic is f32.

For texture coordinate (u, v) (unit 3 reads coordinate 0, 1 or 2 by
`GPUREG_TEXUNIT_CONFIG` bits 8-9):

    with noise:  n = noise(u f_u + p_u, v f_v + p_v);  u += a_u n;  v += a_v n
    shift:       u += 0.5 · [floor(v) odd] (odd) or [floor(v) even] (even); v likewise by u
    clamp:       u, v by their modes;  g = clamp(G(u, v), 0, 1)
    colour:      f = clamp(F_rgb(g), 0, 1);  x = f · width;  i = min(floor(x), width - 1)
                 texel = colour[(offset + i) mod 256] (+ 2 · diff · (x - i) when linear)
    alpha:       separate: 255 · F_alpha(G_alpha(u, v)), else the colour table's alpha

with `F(x)` a 128-entry table read at `min(floor(128 x), 127)` plus its
difference times the rest, and the noise a gradient noise: for each corner
of the unit cell, a 2-bit hash picks the gradient (±1, ±1), the corner's
value is its dot product with the offset to the point, and the four are
blended by the noise table of the fractional coordinates.

| Rule | Status |
|---|---|
| Register fields: clamps (0-2, 3-5), RGB and alpha functions (6-9, 10-13), separate alpha (14), noise (15), shifts (16-17, 18-19), LOD bias float1.5.10 split over PROCTEX0 20-27 and PROCTEX4 19-26; amplitude fixed1.3.12, phase and frequency float1.5.10; filter, min/max LOD, width (11-18); four level offsets | documented |
| Table numbers (noise 0, RGB map 2, alpha map 3, colour 4, colour difference 5), FIFO from the index, index wrapping in 8 bits | documented numbers (the wrap, as the lighting FIFO, assumed) |
| Map and noise entries: bits 0-11 the value, 12-23 the signed difference, both over 4096 | documented (citro3d `ProcTexLut_FromArray` scales by 0xFFF and masks the difference) |
| Colour table: RGBA8 entries; the difference table holds half the forward difference (signed 8-bit) | documented |
| Base functions U, U², V, V², (U+V)/2, (U²+V²)/2, sqrt(U²+V²), min, max | documented |
| rmax = ((U + V) / 2 + sqrt(U² + V²)) / 2 | assumed (the page names it only) |
| Functions 10-15 act as U; G clamped to [0, 1] | assumed |
| Clamp to zero: 0 outside [0, 1]; edge: clamp to [0, 1]; symmetrical repeat: the fraction; mirrored repeat: period 2, reflected; pulse: 0 below half a period, 1 above; modes 5-7 act as edge | documented names; the formulas assumed |
| Odd/even shift: add half a period where the other coordinate's integer part is odd/even, before the clamp | assumed |
| Map tables read at `min(floor(128 x), 127)`, value + difference times the rest | assumed (the lighting tables' rule; citro3d builds entry i from f(i/128)) |
| Colour index `min(floor(f width), width - 1)` from the level-0 offset, mod 256; linear adds `2 · diff · rest` | assumed |
| Filters 1, 3, 5 interpolate, 0, 2, 4 do not; the mipmap levels, min/max LOD and LOD bias are not modeled (level 0 always) | assumed |
| Separate alpha: `255 · F_alpha(G_alpha)` rounded; else alpha from the colour table | documented bit; the value assumed |
| Noise: gradient noise from amplitude, frequency and phase, blended by the noise table | documented parameters; the noise function, its hash and its lattice are relift's choice |
| Texel components rounded to 8 bits as `floor(x + 0.5)` clamped to 0..255 | relift's choice |

The fragment form reads the parameters at `frag::DATA_PROCTEX` (f32) and
the tables after the lighting tables at binding 5 (`frag::DATA_PT_LUT`).
The tests (`tests/proctex.rs`) pin each function, clamp mode, filter, the
shift, separate alpha, the offset, the RGB map and the noise against
values worked by hand, and run random register states on the compute form
against `frag::eval`.

## Output merger

Sources: 3dbrew framebuffer registers (0x100-0x11E) and early depth
registers (0x61, 0x62, 0x6A, 0x118), libctru `gpu/enums.h` (zlib) for the
format and logic-op names. Its shape follows `gpus/r700/src/blend.rs`: the
PICA200's blend factors and equations are numbered like `VkBlendFactor` and
`VkBlendOp`, and its stencil operations like `VkStencilOp`, so the host's
fixed-function blend unit is the merger (`merger::vulkan`). Compare
functions and logic ops are renumbered. `merger::merge` is the reference
the known-answer tests pin.

| Rule | Status |
|---|---|
| Fields of COLOR_OPERATION, BLEND_FUNC, LOGIC_OP, BLEND_COLOR, STENCIL_TEST, STENCIL_OP, DEPTH_COLOR_MASK, the buffer access, format, location and dimension registers | documented |
| Blend equations 5-7 act as add | documented ("appear to behave") |
| Blend arithmetic `(s fs ± d fd + 127) / 255`, clamped; min/max ignore the factors; SRC_ALPHA_SATURATE is 1 for alpha | assumed (OpenGL semantics; 8-bit rounding unknown) |
| Depth test bit off acts as always but the write bit still writes | documented |
| Stencil: `(ref & mask) func (stored & mask)`; ops by fail/zfail/zpass; the "buffer mask" limits the bits written | documented fields; OpenGL semantics assumed |
| Order: stencil test, depth test, stencil update, then colour (blend or logic op) and write masks; the alpha test (in `frag`) comes first | assumed (OpenGL order) |
| COLORBUFFER_READ/DEPTHBUFFER_READ off read zero; the WRITE registers gate writes | assumed |
| Early depth (EARLYDEPTH_TEST1/2, FUNC 0 >=, 1 >, 2 <=, 3 <) decoded; its separate buffer is not modeled | documented fields |
| Colour pixels: little-endian words, red in the high bits (RGBA8 bytes A, B, G, R; RGB8 B, G, R) | documented ("reverse byte order") |
| 8-bit to n-bit truncation on write, bit replication on read | assumed |
| D16 two bytes, D24 three, D24S8 depth in bits 0-23 and stencil in 24-31; depth quantized as `round(z (2^n - 1))` | layout documented (libctru); quantization assumed |
| 8x8 tiles in rows, Z order inside (as textures) | documented (8x8 block mode) |
| The first row in memory is the window's top (y up), as in textures | assumed (citro3d's tilted projections and the LCD's column scan-out agree) |
| 32x32 block mode | refused: the layout is not documented |

What fixed function cannot do exactly, and how it is handled:

- Blending: the host's UNORM8 blending is not bit-exact to the assumed
  `(x + 127) / 255` rounding (Vulkan allows any error within the format's
  precision). This is a documented approximation; `merge` is the exact
  reference should a shader-side blend (framebuffer fetch, as
  `gpus/flipper` does for the EFB) ever be needed.
- Logic ops need the device's `logicOp` feature (absent on MoltenVK and
  many Android drivers). Without it COPY, NOOP and CLEAR are expressed with
  blend state and the other 13 are refused with `Unsupported`; a
  framebuffer-fetch path is the way to cover them.
- Render targets are host images in the format of the PICA200's buffer
  (`framebuffer::ColorFormat::host_formats`, `DepthFormat::host_formats`;
  the runtime takes the first its device supports):

  | PICA200 | Host format, then fallbacks |
  |---|---|
  | RGBA8 | R8G8B8A8_UNORM |
  | RGB8 | R8G8B8A8_UNORM, alpha writes masked (`merger::vulkan`): no common three-byte render format |
  | RGB565 | R5G6B5_UNORM_PACK16, B5G6R5, R8G8B8A8 |
  | RGBA5551 | R5G5B5A1_UNORM_PACK16, B5G5R5A1, A1R5G5B5, R8G8B8A8 |
  | RGBA4 | R4G4B4A4_UNORM_PACK16, B4G4R4A4, R8G8B8A8 |
  | D16 | D16_UNORM, X8_D24_UNORM_PACK32, D32_SFLOAT |
  | D24 | X8_D24_UNORM_PACK32, D32_SFLOAT, D24_UNORM_S8_UINT, D32_SFLOAT_S8_UINT |
  | D24S8 | D24_UNORM_S8_UINT, D32_SFLOAT_S8_UINT |

  A packed format of the buffer's own widths holds its pixels bit for bit
  (`framebuffer::untile_host`, `tile_host`), so loading and writing back
  are exact and the host blends and depth-tests at the buffer's precision:
  each draw's result is stored at 4, 5 or 6 bits before the next one reads
  it, as on the hardware, where an RGBA8 image quantized once at the end
  of the list was off by one step after two blended draws. A wider fallback
  is quantized when it is written back (the old behaviour). Without
  blending the fragment form truncates its output to the buffer's widths
  (`frag::Config::out_bits`, written as `v / (2^n - 1)`), so the host's
  round-to-nearest conversion stores the hardware's truncation.
- Gas and shadow fragment operation modes are refused.

## Geometry shaders

The PICA200 runs a geometry program on one of its four shader units after
the vertex program, over the vertex program's output registers. relift
runs both as Vulkan compute passes and then draws their output with an
ordinary pipeline:

1. The vertex pass (`Form::VertexCompute`) runs the vertex program once
   per vertex the draw fetched (each index once) and stores its sixteen
   output registers (`RECORD_WORDS` words) per vertex.
2. The geometry pass (`Form::Geometry`) runs the geometry program once per
   primitive. Its inputs come from a table `cmd` builds from the index list
   and the mode (`GATHER_BINDING`): for each invocation, (target, source)
   pairs naming which record register lands in which `v` or `c` register.
   SETEMIT and EMIT write a four-slot vertex buffer in function memory; an
   EMIT with the primitive flag stores slots 0, 1, 2 (0, 2, 1 with the
   winding flag) as a triangle at the invocation's next place in the
   output (`OUT_BINDING`), `capacity` triangles per invocation.
3. The draw binds that buffer as its vertex buffer (each vertex a record,
   so register n reads as attribute n) with a vertex shader that moves
   each output register through the geometry unit's output map and the
   depth map, as the vertex form does. Unused triangle places stay zero
   (the runtime clears the buffer) and have no area.

Why compute and not a Vulkan geometry shader: MoltenVK and many Android
drivers have no `geometryShader` feature, and relift's hosts include
macOS, iOS and Android; a compute pass works on every Vulkan device. It
also keeps the translation in the form the vertex program already has (a
dispatch loop over integer f24 arithmetic, the same code in every form),
and the PICA200's emit model (a reusable four-vertex buffer, per-primitive
winding) does not map onto GLSL's strips anyway. `gpus/nv` made the same
choice for MoltenVK (`Options::gs_compute`). The cost is a capacity per
invocation: `cmd::emit_bound` walks every path of the program to bound the
primitives it can emit; a program that loops (the particle sample) gets
an even share of `GS_TRIANGLES`. Nothing runs on the CPU at draw time
but the table (index bookkeeping).

| Rule | Status |
|---|---|
| GEOSTAGE_CONFIG bits 0-1 = 2 turns the geometry stage on; bit 31 the variable-size mode | documented |
| `GPUREG_GSH_*` (0x280-0x2AD) are the vertex unit's registers less 0x30 | documented (register list), libctru `regOffset` |
| VSH_COM_MODE bit 0 clear: the vertex unit's program, descriptors and float uniforms also go to the geometry unit | documented ("propagated"); applied to code, descriptors and floats (assumed: uniforms and outmap mask too in the text) |
| GSH_INPUTBUFFER_CONFIG bits 0-3 = input registers per invocation - 1 (the stride); bit 8 set in the variable and fixed modes | documented fields; libctru's writes |
| GSH_MISC0: bits 0-7 the mode (0 point, 1 variable, 2 fixed); fixed mode: vertices - 1 in 8-11, stride - 1 in 12-15, first float register in 16-23 | libctru `shaderProgramConfigure` (3dbrew documents only the two magic values) |
| GSH_MISC1 bits 0-4: vertices with full attributes - 1 (variable mode) | libctru; 3dbrew names the field "subdivision type" |
| The geometry unit's output map registers (`GPUREG_SH_OUTMAP_*`, `GPUREG_GSH_OUTMAP_MASK`) describe the rasterized vertices | documented (shared registers), libctru writes the geometry DVLE's map |
| VSH_OUTMAP_TOTAL1 bits 0-3 + 1 = the vertex unit's output registers | documented |
| Point mode: the vertex outputs in draw order are one stream of registers, `stride` per invocation, register k to `v` (permutation k) | picasso manual ("input stride and input permutation"); the stream reading is assumed |
| Variable mode: each primitive in the index list is prefixed by its vertex count n; c0 = n in all components, then full vertices from c1, `stride` registers each, then one register (position) per extra vertex | picasso manual; register order assumed |
| Fixed mode: each `vertices` indices are a primitive, its registers from `c first`, `stride` a vertex | picasso manual, libctru |
| Uniforms the table does not replace keep the geometry unit's values | assumed |
| SETEMIT sets the slot (0-3), primitive and winding flags of the next EMIT; the slots are not cleared after a primitive | documented ("working hypothesis") |
| A primitive is slots 0, 1, 2 in that order; the winding flag swaps 1 and 2 | assumed (3dbrew: the flag "controls the winding") |
| EMIT copies the output registers as they are at the EMIT | assumed |
| EMIT and SETEMIT reached by a vertex program end its invocation (the vertex and geometry entry points share one program, so they are translated, not refused) | relift's choice |

## Gaps

- Drawing (`cmd`, `runtime/guests/3ds/pica.c`): the render targets are
  loaded from guest memory when a list starts drawing to them and written
  back when it ends, so CPU writes during a list are not seen; a device
  without a buffer's own packed format falls back to a wider one
  (quantized on write-back), and the host's 8-bit-in, n-bit-out blend
  rounding is the host's, not the assumed `(x + 127) / 255` then
  truncation (equal on the tested cases); the attribute loaders' fixed per-buffer
  layout follows libctru's `GPUREG_ATTRIBBUFFERi_CONFIG` reading; texture
  units 1 and 2 use their own coordinates; shadow, projection and
  disabled unit-0 types stop the draw.

- Geometry shaders (see "Geometry shaders"): the four-vertex buffer's
  reuse, winding and the variable and fixed modes follow 3dbrew's
  hypothesis and libctru's register writes, not hardware runs; an
  invocation's primitives past its capacity are dropped; the reserved
  (hardware) subdivision of `GPUREG_GSH_MISC0` = 1 with no geometry program
  is not modeled; a geometry program that loops is bounded by
  `cmd::GS_TRIANGLES` split between invocations.
- The arithmetic marked assumed above needs hardware or Azahar runs (used
  as an unmodified binary oracle only); none were available to this crate.
- RCP/RSQ/EX2/LG2 are not bit-exact to the hardware: their precision is
  not documented.
- Writing the same output component twice (reported to hang the GPU) is
  not detected.
- DVOJ (unlinked object) files are not parsed.
- Fragment lighting: most of the equations are assumed (see "Fragment
  lighting"); light environments 7 and 9-15 and bump mode 3 are refused;
  shadow maps are taken as the bound texture's colour (no depth compare,
  no penumbra from `GPUREG_FRAGOP_SHADOW`); the hardware's fixed-point
  precision for the vector math is unknown (f32 here).
- The procedural texture's arithmetic is assumed beyond the register
  layout (see "Procedural texture"): its noise is not the hardware's, and
  its mipmap levels and LOD are not modeled.
- Gas (fog mode 7), shadow and projection textures (unit 0 types 2-4)
  are refused by the fragment form; cube maps filter across face edges
  as the host's seamless cube sampling does (the PICA's edge behaviour is
  unknown); texture
  filtering, wrap, border colour and LOD are the sampler the runtime binds.
- The combiner and fog rounding marked assumed above needs hardware or an
  unmodified-binary oracle run.
- The output merger's 8-bit rounding is assumed and the host's blend is
  an approximation of it; logic ops without the `logicOp` feature, gas and
  shadow modes, 32x32 block buffers and the early depth buffer are not
  translated.
- Uniform and attribute layout in the vertex form is a plain convention;
  linking to the fragment stage, attribute formats and the fixed-function
  output map registers are the runtime's job.
