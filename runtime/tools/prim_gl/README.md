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
