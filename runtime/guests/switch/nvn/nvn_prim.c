#include "nvn_memory.h"
/**
 * @file nvn_prim.c
 * @brief Draws of the primitive modes the host has no topology of, as lists.
 *
 * NVN draws NVN_DRAW_LINE_LOOP, NVN_DRAW_QUADS, NVN_DRAW_QUAD_STRIP and NVN_DRAW_POLYGON natively on the console's
 * GPU; Vulkan has none of them. The draw becomes an indexed line or triangle list whose indices give what the GPU
 * rasterizes. What it rasterizes was measured on an NVIDIA GPU (RTX 3070, driver 615.78.08) through OpenGL's
 * compatibility modes, which drive the same hardware primitives, with runtime/tools/prim_gl: a candidate list
 * matches when every pixel of a float target is the same as the native draw's, for smooth colors (which shows the
 * diagonal a quad is split along), flat colors under each provoking vertex convention, gl_PrimitiveID, and additive
 * blending (overdraw):
 *
 * - A polygon is a fan from its first vertex: triangles (v0, vi, vi+1). Its first vertex provokes under both
 *   conventions.
 * - A quad (v0 v1 v2 v3) is split along v0-v2: triangles (v0, v1, v2) and (v0, v2, v3). Under the first vertex
 *   convention v0 provokes; under the last v3 provokes for the whole quad, the triangle without v3 included.
 * - Quad i of a quad strip is (v2i, v2i+1, v2i+3, v2i+2), split along v2i-v2i+3: triangles (v2i, v2i+1, v2i+3) and
 *   (v2i, v2i+3, v2i+2). v2i provokes under the first vertex convention and v2i+3 under the last, the GL rules.
 * - A line loop is its line strip and the segment from its last vertex to its first; two vertices draw their segment
 *   both ways. Each segment provokes as a line strip's does.
 * - A quad or a polygon is one primitive to gl_PrimitiveID; each segment of a line loop is one.
 * - Primitive restart ends the polygon, loop or strip, and a quad list counts its four vertices again after it.
 *
 * Each triangle's vertices are turned (never swapped, so its winding and the face culling sees stay the same) to put
 * the vertex that provokes in the host's provoking slot. What a list cannot repeat (nvn_prim_inexact) stops the draw
 * with the reason.
 */
#include "nvn_vk.h"
#include "nvn_index.h"

#include <string.h>

bool nvn_prim_expands(uint32_t mode)
{
    return mode == NVN_DRAW_LINE_LOOP || mode == NVN_DRAW_QUADS || mode == NVN_DRAW_QUAD_STRIP ||
           mode == NVN_DRAW_POLYGON;
}

uint64_t nvn_prim_expand_max(uint32_t count) { return 3ull * count; }

/** @brief Writes triangle (a, b, c) at out + n turned so that the vertex in slot p (0, 1, 2) lands in the host's slot. */
static uint32_t tri(uint32_t *out, uint32_t n, uint32_t a, uint32_t b, uint32_t c, uint32_t p, bool host_last)
{
    uint32_t v[3] = { a, b, c }, at = host_last ? (p + 1) % 3 : p;
    out[n] = v[at];
    out[n + 1] = v[(at + 1) % 3];
    out[n + 2] = v[(at + 2) % 3];
    return n + 3;
}

uint32_t nvn_prim_expand(uint32_t mode, const void *idx, uint32_t itype, uint32_t count, bool restart, bool guest_last,
                         bool host_last, uint32_t *out)
{
    return nvn_prim_expand_marker(mode, idx, itype, count, restart, 0xffffffffu, guest_last, host_last, out);
}

uint32_t nvn_index_mask(uint32_t itype) { return itype == 0 ? 0xffu : itype == 1 ? 0xffffu : 0xffffffffu; }

bool nvn_restart_rewrite(const void *idx, uint32_t itype, uint32_t count, uint32_t marker, uint32_t *out)
{
#ifdef NVN_INDEX_TEST
    nvn_test_restart_destination(itype, count, out);
#endif
    if (itype > 2)
        return false;
    uint32_t all = nvn_index_mask(itype), m = marker & all;
    bool ok = true;
    for (uint32_t i = 0; i < count; i++) {
        uint32_t x = nvn_index_load(idx, itype, i);
        if (x == m)
            out[i] = 0xffffffffu;
        else {
            out[i] = x;
            if (x == 0xffffffffu)
                ok = false;
        }
    }
    return ok;
}

uint32_t nvn_prim_expand_marker(uint32_t mode, const void *idx, uint32_t itype, uint32_t count, bool restart,
                                uint32_t marker, bool guest_last, bool host_last, uint32_t *out)
{
    if (!nvn_prim_expands(mode) || (idx && itype > 2))
        return 0;
    uint32_t n = 0, all = marker & nvn_index_mask(itype);
    uint32_t w[4] = { 0 }, j = 0, first = 0;
    for (uint32_t i = 0;; i++) {
        uint32_t at = i;
#ifdef NVN_INDEX_TEST
        nvn_test_restart_step(&i, &count, &at);
#endif
        if (i == count) /* Do not increment past UINT32_MAX. */
            break;
        uint32_t x = idx ? nvn_index_load(idx, itype, at) : at;
        if (restart && idx && x == all) {
            if (mode == NVN_DRAW_LINE_LOOP && j >= 2) {
                out[n++] = w[(j - 1) & 3];
                out[n++] = first;
            }
            j = 0;
            continue;
        }
        if (j == 0)
            first = x;
        w[j & 3] = x;
        switch (mode) {
        case NVN_DRAW_QUADS:
            if (j == 3) {
                n = tri(out, n, w[0], w[1], w[2], guest_last ? 2 : 0, host_last);
                n = tri(out, n, w[0], w[2], w[3], guest_last ? 2 : 0, host_last);
                j = (uint32_t)-1;
            }
            break;
        case NVN_DRAW_QUAD_STRIP:
            if (j >= 3 && j % 2 == 1) {
                uint32_t a = w[(j - 3) & 3], b = w[(j - 2) & 3], c = w[(j - 1) & 3];
                n = tri(out, n, a, b, x, guest_last ? 2 : 0, host_last);
                n = tri(out, n, a, x, c, guest_last ? 1 : 0, host_last);
            }
            break;
        case NVN_DRAW_POLYGON:
            if (j >= 2)
                n = tri(out, n, first, w[(j - 1) & 3], x, 0, host_last);
            break;
        default:
            if (j >= 1) {
                out[n++] = w[(j - 1) & 3];
                out[n++] = x;
            }
            break;
        }
        j++;
    }
    if (mode == NVN_DRAW_LINE_LOOP && j >= 2) {
        out[n++] = w[(j - 1) & 3];
        out[n++] = first;
    }
    return n;
}

const char *nvn_prim_inexact(uint32_t mode, bool guest_last, const nvn_prim_draw *d)
{
    if (!nvn_prim_expands(mode))
        return NULL;
    if (d->xfb && d->flat_inputs && guest_last && mode == NVN_DRAW_QUAD_STRIP)
        return "the second triangle needs a rotation to provoke from the last vertex, changing the feedback order";
    if (d->vertex_atomics)
        return "its vertex program has atomics, and a list runs it once per use of a vertex where the console's GPU "
               "runs it once per vertex";
    if (mode == NVN_DRAW_LINE_LOOP)
        return NULL;
    if (!d->fill)
        return "the polygon mode draws lines or points, and the console's GPU draws only the outline or the corners "
               "of the whole polygon, without the inner edges of its triangles";
    if (d->primitive_id)
        return "its fragment program reads gl_PrimitiveID, which counts a whole quad or polygon as one primitive";
    if (mode == NVN_DRAW_QUADS && guest_last && d->flat_inputs)
        return "the last vertex provokes and its fragment program has flat inputs: the console's GPU takes a quad's "
               "flat values from its fourth vertex in both triangles it splits it into along v0-v2, which no host "
               "triangle list repeats";
    return NULL;
}

uint32_t nvn_interlock_size(VkPrimitiveTopology t)
{
    switch (t) {
    case VK_PRIMITIVE_TOPOLOGY_POINT_LIST:
        return 1;
    case VK_PRIMITIVE_TOPOLOGY_LINE_LIST:
    case VK_PRIMITIVE_TOPOLOGY_LINE_STRIP:
        return 2;
    case VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST:
    case VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP:
    case VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN:
        return 3;
    default:
        return 0;
    }
}

uint32_t nvn_interlock_prims(VkPrimitiveTopology t, const void *idx, uint32_t itype, uint32_t first, uint32_t count,
                             bool restart, uint32_t marker, bool last, uint32_t *out)
{
    uint32_t size = nvn_interlock_size(t);
    if (!size || (idx && itype > 2))
        return UINT32_MAX;
    bool list = t == VK_PRIMITIVE_TOPOLOGY_POINT_LIST || t == VK_PRIMITIVE_TOPOLOGY_LINE_LIST ||
                t == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    uint32_t all = idx ? marker & nvn_index_mask(itype) : 0, n = 0, j = 0, w[3] = { 0 }, centre = 0;
    for (uint32_t i = 0; i < count; i++) {
        uint32_t x = idx ? nvn_index_load(idx, itype, first + i) : first + i;
        if (idx && restart && x == all) {
            j = 0;
            continue;
        }
        if (idx && x == 0xffffffffu)
            return UINT32_MAX;
        uint32_t *o = out + (size_t)n * size;
        if (list) {
            w[j++] = x;
            if (j == size) {
                memcpy(o, w, 4u * size);
                n++;
                j = 0;
            }
            continue;
        }
        if (j == 0)
            centre = x;
        if (j >= size - 1) {
            if (t == VK_PRIMITIVE_TOPOLOGY_LINE_STRIP) {
                o[0] = w[0];
                o[1] = x;
            } else if (t == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN) {
                o[0] = centre;
                o[1] = w[1];
                o[2] = x;
            } else if ((j - 2) % 2 == 0) {
                o[0] = w[0];
                o[1] = w[1];
                o[2] = x;
            } else if (last) {
                o[0] = w[1];
                o[1] = w[0];
                o[2] = x;
            } else {
                o[0] = w[0];
                o[1] = x;
                o[2] = w[1];
            }
            n++;
        }
        if (size == 2)
            w[0] = x;
        else if (j == 0)
            w[0] = x;
        else if (j == 1)
            w[1] = x;
        else {
            w[0] = w[1];
            w[1] = x;
        }
        j++;
    }
    return n;
}

const char *nvn_interlock_refuse(const nvn_interlock_draw *d)
{
    if (!nvn_interlock_size(d->topology))
        return "its topology (adjacency or patches) is not split into primitives";
    if (d->geometry || d->tessellation)
        return "a geometry or tessellation program can make overlapping primitives of one input primitive";
    if (d->primitive_id)
        return "its fragment program reads PrimitiveId, which restarts at each sub-draw";
    if (d->feedback)
        return "transform feedback captures the draw";
    if (d->counting)
        return "counters count the draw";
    if (d->depth_bounds)
        return "a depth bounds snapshot spans the draw";
    return NULL;
}

int nvn_interlock_mode(const char *v) { return v && !strcmp(v, "fallback") ? NVN_INTERLOCK_FALLBACK : NVN_INTERLOCK_AUTO; }
