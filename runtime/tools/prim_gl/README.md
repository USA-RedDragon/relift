# prim_gl

Measures how an NVIDIA GPU draws the primitive modes Vulkan has no
topology for: GL_LINE_LOOP, GL_QUADS, GL_QUAD_STRIP and GL_POLYGON. NVN
draws the same hardware primitives on the console. For each mode it
draws the native mode and some candidate line or triangle lists into a
float target. For each candidate it prints how many pixels differ from
the native draw, for smooth colors, flat colors under each provoking
vertex convention, gl_PrimitiveID, polygon mode GL_LINE, primitive
restart and additive blending. 0 means a match. runtime/guests/switch/nvn/nvn_prim.c
follows the candidates that give 0.

Build and run on Linux with the NVIDIA driver (headless, EGL device):

    clang -std=c11 -O2 tools/prim_gl/prim_gl.c -lEGL -lOpenGL -lm -o prim_gl
    ./prim_gl

Results on an RTX 3070 (NVIDIA 615.78.08):

- Polygon: a fan from v0 (smooth 0). Flat color comes from v0 under both
  conventions (`fan0_v0first` 0 with the first vertex convention,
  `fan0_v0last` 0 with the last).
- Quads: split along v0-v2 (smooth: `split02` 0, `split13` all pixels).
  First vertex convention: v0 provokes (`split02` 0). Last vertex
  convention: v3 provokes the whole quad (`split13_v3last` 0 for flat,
  but that split's smooth colors are wrong). No triangle list gives
  both, so the last vertex convention with flat inputs has no exact list.
- Quad strip: quad i is (v2i, v2i+1, v2i+3, v2i+2), split along
  v2i-v2i+3. v2i provokes under the first vertex convention and v2i+3
  under the last (`split03_v0first` and `split03_v3last` 0).
- Line loop: the line strip plus the closing segment. A loop of two
  vertices draws its segment twice (`twice` 0 when blended).
- gl_PrimitiveID counts a whole quad or polygon as one primitive. No
  list matches it.
- Polygon mode GL_LINE draws only the outline of a quad or polygon, not
  the inner edges of its triangles. No triangle list matches it.
- Restart ends a polygon, loop or strip. A quad list counts its four
  vertices again after a restart (`recount` 0).

## Stream-out order

`feedback()` captures vertex IDs 0 through 7 with rasterization off, and
queries `GL_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN`. NVIDIA RTX 3090,
615.78.08, GL 4.6 compatibility: no GL errors. The rows below are the
**NVIDIA hardware proxy** used for NVN, not measurements from a console.
The mode numbers come from Longshot `gpu/render/nvn_api.h:724–738`.
`gpu/vk/draw_key.h:73–89` maps raster topologies (no 2 or 8);
`gpu/vk/vk_draw.cpp:8809–8835` confirms the two-triangle split for 7.
Neither specifies feedback order. In particular, raster provoking-vertex
rotations are not a way to infer it.

| Mode | Count | Captured primitives (first provoking; last if different) |
|---|---:|---|
| 0 points | 8 | 0 1 2 3 4 5 6 7 |
| 1 lines | 4 | 01 23 45 67 |
| 2 loop | 8 | 01 12 23 34 45 56 67 70 |
| 3 line strip | 7 | 01 12 23 34 45 56 67 |
| 4 triangles | 2 | 012 345 |
| 5 triangle strip | 6 | 012 132 234 354 456 576; last: 012 213 234 435 456 657 |
| 6 fan | 6 | 120 230 340 450 560 670; last: 012 023 034 045 056 067 |
| 7 quads | 4 | 012 023 456 467 |
| 8 quad strip | 6 | 013 032 235 254 457 476 |
| 9 polygon | 6 | 012 023 034 045 056 067 |
| 10 lines with adjacency | 2 | 12 56 |
| 11 line strip with adjacency | 5 | 12 23 34 45 56 |
| 12 triangles with adjacency | 1 | 024 |
| 13 triangle strip with adjacency | 2 | 024 264; last: 024 426 |

These are **vertex-only** draws. A geometry stage sees adjacency vertices
as inputs and captures its own emitted primitives, not the input table.
14 (patches) requires tessellation: the input count alone does not determine
the tessellator's output or the feedback size. This probe does not run it.

`PRIM_GL_LIMIT=1` binds only 20 bytes, enough for five vertex IDs. The same
GPU writes five points, two whole lines or one whole triangle (e.g. line
strip `01 12`, triangle strip `012`), leaving the remaining words untouched.
