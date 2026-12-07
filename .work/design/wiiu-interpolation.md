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
