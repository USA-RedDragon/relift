# Wii U: attribute interpolation exact on every host

Status: evidence and proposal, not implemented (2026-12-07).

## The problem

gx2_triangle and gx2_gyro_cube equal Cemu's frames in every pixel when
relift draws on llvmpipe (and Cemu runs its OpenGL renderer on llvmpipe).
On the RTX 3090 (driver 615.78.08) 98,886 (triangle) and 53,626 (cube)
pixels come out one level lower in one or more channels. Both programs
only pass an interpolated vertex colour to the colour export, so the
difference is in what the host does between the vertex outputs and the
8-bit colour buffer: barycentrics, interpolation arithmetic, and the
float-to-UNORM8 conversion. Vulkan leaves all three open: interpolation
precision is implementation-defined, and float-to-normalized conversion
"should" round to nearest (vkspec §3.10.2: `convertFloatToUint` returns
"one of the two ... closest" values). "Equals Cemu on llvmpipe" is
therefore also host-dependent: Cemu uses the host's interpolation too.

## What the AMD documents say (facts)

Read for this note: R700-Family ISA (March 2009,
`ref/amd/R700-Family_Instruction_Set_Architecture.pdf`), R600 ISA, the
R6xx/R7xx 3D register guide (`ext/amddoc/r6.pdf`, Jan 2009), the R6xx/R7xx
3D programming guide (x.org `R6xx_R7xx_3D.pdf`) and the Evergreen ISA
(x.org, 2010; Latte's successor family, used only where it documents a
mechanism the R7xx documents name but do not describe).

1. Where interpolation happens. R6xx/R7xx 3D guide §2.1.3 and §2.3.2: the
   scan converter (SC) produces pixels with barycentrics (I, J); the
   shader pipe interpolator (SPI) reads the per-vertex parameters from
   the SX parameter cache and "interpolates that data along with
   barycentric data (I,J) from the SC", then loads the results into the
   pixel shader's GPRs. On R7xx this is fixed function before the
   program runs: the R700 ISA has no interpolation instructions (§2
   Table 2.3 only says data is associated with vertices "by means of
   linear interpolation across the primitive").
2. Modes. SPI_PS_IN_CONTROL_0: PERSP_GRADIENT_ENA, LINEAR_GRADIENT_ENA,
   BARYC_SAMPLE_CNTL, POSITION_CENTROID, PARAM_GEN (persp/linear x
   center/centroid). SPI_PS_INPUT_CNTL_n: FLAT_SHADE, SEL_CENTROID ("Use
   IJ data sampled at pixel centroid"), SEL_LINEAR ("Use IJ data from
   linear gradients"), CYL_WRAP, PT_SPRITE_TEX. PA_SU_SC_MODE_CNTL:
   PERSP_CORR_DIS ("Disables perspective correction for all attributes"),
   PROVOKING_VTX_LAST (flat shading: first vertex D3D, last OGL). So the
   SC delivers perspective-correct I, J (default) or screen-linear I, J,
   and every attribute is a function of (I, J) and the three vertices'
   values.
3. The formula, as the next family documents it. Evergreen ISA §8.3.2/
   §8.3.3 and INTERP_XY (p. 9-111): parameters are stored per primitive
   as P0, P1 - P0, P2 - P0 (12 dwords), and `dst = P0 + P10 * i + P20 *
   j`, computed as a MULADD whose result "is not rounded or normalized
   before entering" the DOT-path add, "so the result is not an IEEE
   compliant ADD". The R7xx SPI does the same job in fixed function; its
   arithmetic (operand order, the intermediate width, the rounding) is
   not documented anywhere I found. Whether R7xx stores P10/P20
   differences the same way is an inference, not a fact.
4. Vertex positions. PA_SU_VTX_CNTL: PIX_CENTER (0.0 D3D / 0.5 OGL),
   ROUND_MODE (truncate, round, round to even, round to odd) and
   QUANT_MODE (1/16 ... 1/256 pixel) for the IEEE-to-fixed conversion of
   window x, y. relift's GX2 default state (`gx2.c`, as GX2 sets it)
   writes PIX_CENTER 1, ROUND_MODE 0 (truncate), QUANT_MODE 5 (1/256).
   The precision of I, J themselves is not given (the only "24 bit
   barycentric" in the register guide, VGT_GRP_FIX_1_23_TO_FLOAT, is the
   tessellator's, not the SC's).
5. Into the colour buffer. CB_COLORn_INFO: BLEND_FLOAT32 (bit 23): "If
   true, use 32-bit float precision for source colors, else truncate to
   12-bit mantissa precision. This applies even if blending is
   disabled"; ROUND_MODE (bit 25): ROUND_BY_HALF "add 1/2 lsb and then
   truncate", or truncate; BLEND_CLAMP (bit 20) clamps the source to the
   target range before blending; DITHER_ENABLE in CB_COLOR_CONTROL
   overrides ROUND_BY_HALF. relift's GX2InitColorBufferRegs writes, for
   an RGBA8 UNORM buffer as Cemu's GX2 does (0x08100468 for 1280x720),
   BLEND_FLOAT32 0, ROUND_MODE 0 (by half), BLEND_CLAMP 1. So on the
   console the exported float is first cut to a 12-bit mantissa, then
   `floor(f * 255 + 0.5)`-style rounding applies (the exact form of the
   scale is not given). Neither Cemu nor relift does the 12-bit cut
   today: both hand the full float to the host's conversion.

## Other sources

- Cemu (fact only): its decompiler emits GLSL/SPIR-V with ordinary
  `in` varyings (smooth, `noperspective` for SEL_LINEAR, `flat`), so
  interpolation, the UNORM conversion and the 12-bit cut are whatever the
  host does; it differs between hosts the same way relift does.
- decaf-emu (fact only): the same, via SPIR-V input decorations.
- No public hardware capture of these samples exists in the lane; the
  console videos in `~/spare/relift/ref` are re-encodes and cannot
  settle one 8-bit level.

## Can relift compute it in the shader? Yes, host-independently

The GameCube path already does this (gc-wii b0007b7b3, 8a17e7ac8,
9d358d2ef): setup on the CPU, a plane per attribute per triangle, the
fragment program evaluates the planes with unfused IEEE operations and
quantizes as the oracle does. The same structure works for Latte, with
two differences: the vertex program runs on the GPU (Latte programs are
translated SPIR-V, not a CPU transform), and there is no bit-exact
oracle for the R7xx SPI.

Proposal (three steps, each checkable):

1. Host-independent output conversion (small, no setup change). The
   pixel program ends with the CB_COLORn_INFO rule from fact 5: clamp
   (BLEND_CLAMP), cut to a 12-bit mantissa (BLEND_FLOAT32 0), scale and
   round by half (ROUND_MODE 0), and write the integer through an
   R8G8B8A8_UINT view of the target (as the GameCube PE writes
   R32_UINT), so no host conversion runs. Blending needs the blend in the
   program too (the GameCube interlock / tile-ordering paths), so step 1
   is for draws with BLEND_BYPASS or blending off first. Check: on
   llvmpipe and the 3090, count differing pixels of the gx2_triangle
   frame between the two hosts (should drop if the conversion is part of
   the 98,886) and against Cemu (will now differ where the 12-bit cut
   changes a level: that is the console's rule, not a regression).
2. Interpolation in the program. Pass the three vertices' parameter
   values and window positions (after the guest's viewport transform,
   snapped by PA_SU_VTX_CNTL: truncate to 1/256 pixel) to the fragment
   program: either `VK_KHR_fragment_shader_barycentric` (`pervertexKHR`
   inputs; the 3090 reports `fragmentShaderBarycentric = true`, this PC's
   llvmpipe (LLVM 23.1.1) does not list it, the Thor's drivers and
   MoltenVK are unchecked) or, needed at least for llvmpipe, a storage
   buffer of per-primitive records (positions and parameters) that the
   vertex stage writes and the fragment program reads by
   gl_PrimitiveID. The program computes I, J
   from its pixel centre and the snapped positions with exact integer
   edge functions (1/256 grid, 64-bit), perspective-corrects them in
   fp32 with a fixed operation order, and evaluates `P0 + P10*I + P20*J`
   in one fixed form (the Evergreen single-rounding form is the only
   documented one: compute in fp64, or as `fma(P20, J, fma(P10, I, P0))`,
   and say which). Flat, linear and centroid select the inputs as
   SPI_PS_INPUT_CNTL says. Check: the triangle and cube frames give the
   same bytes on llvmpipe, the 3090 and the Thor; the GameCube-style
   sweep counts the differences against Cemu-on-llvmpipe and names each.
3. Make it the console's, when an oracle exists. Every choice in step 2
   that the documents leave open (I, J precision, perspective-division
   order, the add's rounding) is one named constant in the translator.
   A hardware frame of gx2_triangle (a wut build that reads its colour
   buffer back with GX2 and writes it to the SD card, run on a real
   Wii U) settles them by search, the way the GameCube 0.495 / 9/16
   constants were settled against Dolphin's software renderer. Without
   one, relift is identical on every host and documented, but not
   proven to be the console.

Costs and risks: step 2 replaces the host's interpolation for every
pixel program input (more fragment ALU, perspective division per
fragment; fine for Wii U-era scenes on desktop, to be measured on the
Thor); coverage stays the host's (both the 3090 and llvmpipe report
`subPixelPrecisionBits = 8`, the same 1/256 grid as QUANT_MODE 5, but tie-breaking at
exact edges is implementation-defined, so a coverage difference is still
possible and would need the GameCube approach of snapping the positions
sent to the host).

---

# Research pass 2 (2026-12-07): sources, facts table, colour-export verdict

Sources read: AMD R6xx/R7xx 3D register reference (`r6.pdf`, rev 1.0, 26 Jan 2009; text line numbers below are from `pdftotext -layout`), x.org `R6xx_R7xx_3D.pdf`, R700 ISA, Mesa r600 (git 8212596, shallow clone), Cemu and decaf-emu master (shallow clones, facts only). Not reached: the mailing-list / piglit / dEQP result archives and kernel CS checker were not searched in this pass (no network search done for them); items marked "not searched" are open.

## Facts table

| # | Fact | Source | Conf. |
|---|---|---|---|
| 1 | SC emits barycentrics (I,J); SPI reads per-vertex params from SX and "interpolates that data along with barycentric data (I,J) from the SC", then loads GPRs. No arithmetic given. | R6xx_R7xx_3D.pdf §2.3 (txt l.369-377); R700 ISA txt l.705, 761 | high (that it is fixed function); arithmetic unknown |
| 2 | R7xx ISA has no INTERP opcodes (only Evergreen has INTERP_XY etc., Evergreen ISA p.9-111). Mesa emits INTERP_* ALU ops only for Evergreen (`FragmentShaderEG::load_interpolated_input_hw`, sfn_shader_fs.cpp:777) and plain GPR reads for R600/R700 (`FragmentShaderR600::load_interpolated_input_hw` :690 returns `load_input_hw`, a GPR inject). So on R7xx the shader sees already-interpolated values. | Mesa sfn_shader_fs.cpp:637-726 | high |
| 3 | Mesa programs R7xx per-input: SPI_PS_INPUT_CNTL FLAT_SHADE (flat, or colours when flatshade), SEL_CENTROID, SEL_LINEAR (noperspective), PT_SPRITE_TEX; SPI_PS_IN_CONTROL_0 PERSP_GRADIENT_ENA=1, LINEAR_GRADIENT_ENA=need_linear, BARYC_SAMPLE_CNTL for centroid; SPI_INTERP_CONTROL_0 FLAT_SHADE_ENA. Evergreen instead uses SPI_BARYC_CNTL and 6 baryc pairs. | Mesa r600_state.c:2505-2627; evergreen_state.c:3840-4032 | high |
| 4 | Mesa sets PA_SU_VTX_CNTL ROUND_MODE=ROUND_TO_EVEN, QUANT_MODE=1/256 for GL; GX2 (via Cemu/decaf-derived values in relift) uses truncate. | Mesa r600_state.c:576; wiiu-r15 gx2.c | high |
| 5 | Mesa has no comment or workaround about interpolation precision, centroid accuracy, or perspective on r600 (grep of r600_state.c, evergreen_state.c, r600_shader.c, sfn). | grep | medium (absence) |
| 6 | CB_COLORn_INFO.BLEND_FLOAT32 (bit 23): "If true, use 32-bit float precision for source colors, else truncate to 12-bit mantissa precision. This applies even if blending is disabled so that a null blend and blend disable produce the same result." Must be 0 for non-float components <= 12 bits. | r6.pdf txt l.8851-8855 area (field table, p.160-161) | high (text); the width convention unspecified |
| 7 | CB_COLORn_INFO.ROUND_MODE (bit 25): selects "truncating (standard for floats) and rounding (standard for most other cases) to convert blender results to frame buffer components". 0 = ROUND_BY_HALF: "add 1/2 lsb and then truncate"; 1 = truncate (toward zero for float, else toward negative). Overridden by CB_COLOR_CONTROL.DITHER_ENABLE. | r6.pdf txt l.8855-8866, 9021 | high |
| 8 | SOURCE_FORMAT (bit 27) EXPORT_NORM: PS exports "may use a 16-bit per component format that supports 11-bit or smaller UNORM, SNORM, and SRGB"; only allowed if BLEND_CLAMP=1, BLEND_FLOAT32=0 and target has <=11-bit... components; "flushes to zero values with exponent less than 0x70 (values less than 2^-15)". Note: 8-bit UNORM satisfies this. | r6.pdf txt l.8872-8895 | high (text); the 16-bit format itself undefined |
| 9 | GX2 sets for RGBA8 UNORM: SOURCE_FORMAT=EXPORT_NORM (table entry 0x1a = 1), BLEND_FLOAT32=0, ROUND_MODE=0 (by half; float formats set 1), BLEND_CLAMP=1 (off for int/depth), BLEND_BYPASS only for int/depth. Reg value 0x08100468 for 1280x720. | Cemu GX2_Surface.cpp:261-273, GX2_RenderTarget.cpp:80-98; decaf gx2_surface.cpp:385-412 | high |
| 10 | Mesa r600 for 8-bit UNORM on R6xx/R7xx: BLEND_CLAMP set, BLEND_FLOAT32 "never set", ROUND_MODE never set (0 = by half), EXPORT_NORM when clamp && !float32 (comment: optimization, `export_16bpc`). So Mesa's R7xx path is the same CB configuration as Latte's, and piglit-passing on HD4000 depends on it. | Mesa r600_state.c:935-960; r600d.h:378-394 | high |
| 11 | Cemu emits ordinary GLSL/SPIR-V varyings (`flat`, `noperspective`), no 12-bit cut, no explicit rounding. decaf: no CB rounding emulation either. No hardware-test comments found. | Cemu VulkanPipelineCompiler.cpp:43-46; grep of both trees for BLEND_FLOAT32/ROUND_MODE | high |

## Verdict on the colour export (settled as far as documents go)

- The register reference says, for exactly the configuration GX2 programs (BLEND_FLOAT32=0, ROUND_MODE=0, EXPORT_NORM, BLEND_CLAMP=1), that the source colour is **truncated to a 12-bit mantissa** ("applies even if blending is disabled") and the conversion to the 8-bit component is **"add 1/2 lsb, then truncate"**. Confidence the documents mean this: high. Confidence the Latte silicon does exactly this (versus the doc describing a general model while EXPORT_NORM's 16-bit path does something else): medium. Not settled by documents: (a) whether "12-bit mantissa" is 11 or 12 explicit bits; (b) whether EXPORT_NORM's 16-bit-per-component transport (fact 8) quantises before the cut (the text says only that the 16-bit format supports 11-bit-or-smaller UNORM); (c) whether the scale is exactly x*255 or an integer fixed-point multiply; (d) tie behaviour for half-LSB (ROUND_BY_HALF adds then truncates, so ties round up, not to even).
- So the console is *not* IEEE round-to-nearest-even straight to UNORM8, in the documents' model. It is round-half-up after a mantissa truncation.

## How much does it matter for the wut samples? (computed)

gx2_triangle exports a vertex colour interpolated from per-vertex attribute data (aColour/aPosition vertices; each channel is a barycentric combination, in [0,1]). Simulation (`scratch-wiiuref/sim.py`, 20M uniform random fp32 values in [0,1), compared per channel after scaling by 255):

| pipeline A vs B | channel values that differ |
|---|---|
| floor(x*255+0.5) (no cut) vs IEEE RNE | 0 (identical except exact ties, which need x*255 = k+0.5 exactly) |
| cut to 12 explicit mantissa bits + round-half vs RNE | ~1.03% |
| cut to 11 explicit mantissa bits + round-half vs RNE | ~2.06% |
| 12-bit cut + truncate (ROUND_MODE=1) vs RNE | ~51% |

Consequences:
1. The console's 12-bit cut changes about 1-2% of channel values, so per frame of ~100k covered pixels roughly 1-6k pixels (any channel) would differ from Cemu-on-IEEE. Not zero; the exact count needs the sample's real I/J values (not computed: relift's frame buffer path was not run in this pass).
2. The 3090's ~98,886 mismatches (nearly every covered pixel) are far larger than any 12-bit-cut effect (~1-2%). They are compatible with the host **truncating** or interpolating in a different form (51% differ for truncate), or with a different barycentric evaluation, not with round-half vs RNE. So the 12-bit cut is NOT what explains llvmpipe-vs-3090; do the host-independent conversion first (step 1 of the earlier proposal) because it removes that class, but it will not by itself match Cemu.

## Concrete proposal additions

Shader side, per pixel program that writes an RGBA8 UNORM target with the GX2 default (EXPORT_NORM, BLEND_CLAMP=1, BLEND_FLOAT32=0, ROUND_MODE=0): c = clamp(x,0,1) (NaN -> 0 pending test); flush |x|<2^-15 to 0; c = bits(c) & ~((1<<(23-M))-1) with M a named constant (11 or 12); v = floor(c*255 + 0.5) in fp32 with unfused ops; store v via an R8G8B8A8_UINT view. Named constants: M, scale form (x*255 vs fixed point), flush threshold.

Smallest hardware test (a wut program, one draw, no vertex interpolation needed so interpolation cannot confound): a 256x1 RGBA8 UNORM target (or 1280x720 with 1 pixel per value), `GX2SetPixelShader` with a constant-colour export from a uniform array indexed by gl_FragCoord.x; draw a quad; for pixel i export the float whose bits are chosen so it probes the open questions:
- near-tie values k+0.5 over 255 for k=0..254 at float neighbours (x = (k+0.5)/255 with mantissa bits 0, ±1 ulp, ±2^-11, ±2^-12, ±2^-13 relative): resolves M (11 vs 12), round-half-up vs RNE ties, and truncation direction.
- values just below 2^-15, 2^-15, 2^-16 and denormals: the EXPORT_NORM flush.
- 1.0, 1.0+ulp, >1, negative, NaN, +inf: clamp/NaN.
- run it twice: once with the GX2 default colour buffer, once after `GX2SetColorBuffer` with a hand-poked CB_COLOR0_INFO (via GX2 raw register writes) with BLEND_FLOAT32=1, to isolate the cut from the conversion.
Then read the colour buffer back (GX2CopySurface to a linear buffer, or `GX2DrawDone` + invalidate + memcpy for a linear surface) and write the 256-byte results to the SD card. The same program is a Vulkan-free fragment program in GLSL on an RV7xx card under Mesa r600 (probe with `glReadPixels` on an RGBA8 FBO); caveat: Mesa sets the same CB bits, so a Radeon HD 4000 card is a valid reference for the CB (high-plausibility, same R7xx CB block; HD 4000 = RV7xx family like Latte) but not necessarily for Latte-specific tweaks.
Interpolation test (separate draw): a triangle with vertex colours (0,0,0), (1,0,0), (0,1,0) at known 1/256-grid window positions, one scanline per variant, `SEL_LINEAR` and perspective variants, read back, and fit P0 + P10*I + P20*J forms and I,J precision by search.

## Still unknown (not settled)
Interpolator arithmetic and I/J precision on R7xx (no document); 11 vs 12 mantissa bits; EXPORT_NORM 16-bit transport effect; kernel CS checker and piglit/dEQP/mailing-list results (not searched); Mesa history for "round mode" changes (git blame not available in the shallow clone; only the `-S BLEND_FLOAT32` pickaxe was tried); whether an HD 4000 shares Latte's SPI/CB (same family, not verified in a Latte-specific source).
