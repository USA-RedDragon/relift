#include "nvn_memory.h"
#include "nvn_module.h"
#include "nvn_pipe.h"
#include "spirvval.h"

static const uint32_t subpixel_geometry[] = {
#include "nvn_subpixel_spv.h"
};

static const uint32_t affine_geometry[] = {
#include "nvn_subpixel_affine_spv.h"
};

static const uint32_t flat_geometry[] = {
#include "nvn_subpixel_flat_spv.h"
};

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/**
 * @brief The vertices one invocation of the flat span program may emit with the flat locations in flat, within the
 * limits every device with geometryShader has (maxGeometryTotalOutputComponents 1024, maxGeometryOutputVertices 256).
 */
static uint32_t nvn_flat_vertices(uint32_t flat)
{
    uint32_t most = 1024u / (4u + 4u * (uint32_t)__builtin_popcount(flat));
    return most < 256u ? most : 256u;
}

static void refusal(char *out, size_t size, size_t *at, bool failed, const char *name)
{
    if (failed && *at < size)
        *at += (size_t)snprintf(out + *at, size - *at, " %s", name);
}

/** @brief The flat fragment inputs a draw's span geometry program must carry, or false when it cannot carry them. */
static bool flat_inputs(const nvn_pipe_key *k, const nvn_gfx *st, bool generated, bool triangles, uint32_t *flat,
                        const char **why)
{
    *why = generated ? "generated" : !triangles ? "not-triangles" : k->samples > 1 ? "multisampled" :
           k->depth_clamp ? "depth-clamp" : !k->mods[1] ? "no-fragment" :
           !nvn_module_spans(k->mods[0], false, false) ? "vertex-span" :
           !nvn_module_span_flat(k->mods[1], flat) ? "fragment-not-flat" :
           (*flat & ~nvn_module_vec4_outputs(k->mods[0])) ? "flat-input-not-a-vertex-vec4" :
           k->provoking_last && k->topology != VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST ? "provoking-last-strip" :
           st->subpixel_x > 1 || st->subpixel_y > 1 ? "subpixel-bias-over-1" : NULL;
    for (uint32_t i = 0; !*why && i < k->last_viewport && i < 15; ++i)
        if (k->extra_swizzles[i] != NVN_VIEWPORT_SWIZZLE_IDENTITY)
            *why = "viewport-swizzle";
    if (!*why && nvn_flat_vertices(*flat) < 6)
        *why = "geometry-output-limits";
    return !*why;
}

static size_t nvn_subpixel_refusals(const replay *r, const nvn_pipe_key *k, bool generated, bool triangles,
                                    bool affine, char *out, size_t size)
{
    const nvn_gfx *st = r->st;
    size_t at = 0;
    out[0] = 0;
    refusal(out, size, &at, !g.geometry_shader, "no-geometry-shader");
    refusal(out, size, &at, generated, "generated-geometry");
    refusal(out, size, &at, !triangles, "not-triangles");
    refusal(out, size, &at, st->xfb.on, "transform-feedback");
    refusal(out, size, &at, k->viewport_swizzle != NVN_VIEWPORT_SWIZZLE_IDENTITY, "viewport-swizzle");
    refusal(out, size, &at, k->depth_bounds, "depth-bounds");
    refusal(out, size, &at, k->depth && k->depth_test, "depth-test");
    refusal(out, size, &at, k->shading_rate, "shading-rate");
    refusal(out, size, &at, k->has_locations, "sample-locations");
    refusal(out, size, &at, k->raster_samples, "raster-samples");
    refusal(out, size, &at, k->samples > 4, "samples-over-4");
    bool vspan = nvn_module_spans(k->mods[0], false, false);
    bool fspan = !k->mods[1] || nvn_module_spans(k->mods[1], false, false);
    uint32_t flat;
    const char *flat_why;
    if (at || affine || (!k->last_viewport && !k->depth_clamp && vspan && fspan) ||
        flat_inputs(k, st, generated, triangles, &flat, &flat_why))
        return at;
    refusal(out, size, &at, true, "not-affine(");
    refusal(out, size, &at, generated, "generated");
    refusal(out, size, &at, k->depth, "depth-attachment");
    refusal(out, size, &at, k->stencil, "stencil-attachment");
    refusal(out, size, &at, k->samples > 1, "multisampled");
    refusal(out, size, &at, !k->mods[1], "no-fragment");
    refusal(out, size, &at, !nvn_module_spans(k->mods[0], true, false), "vertex-not-affine");
    refusal(out, size, &at, k->mods[1] && !nvn_module_spans(k->mods[1], true, k->bias_enable),
            k->bias_enable ? "fragment-not-affine-or-reads-depth" : "fragment-not-affine");
    refusal(out, size, &at, true, ")");
    refusal(out, size, &at, k->last_viewport, "multi-viewport");
    refusal(out, size, &at, k->depth_clamp, "depth-clamp");
    refusal(out, size, &at, !vspan, "vertex-span");
    refusal(out, size, &at, !fspan, "fragment-span");
    refusal(out, size, &at, true, "not-flat(");
    refusal(out, size, &at, true, flat_why);
    refusal(out, size, &at, true, ")");
    for (unsigned i = 0; i < 2 && at < size; ++i)
        if (k->mods[i]) {
            at += (size_t)snprintf(out + at, size - at, " [");
            if (at < size)
                at += (size_t)nvn_module_span_why(k->mods[i], out + at, size - at);
            refusal(out, size, &at, true, "]");
        }
    return at < size ? at : size - 1;
}

int nvn_subpixel_plan(replay *r, nvn_pipe_key *k)
{
    const nvn_gfx *st = r->st;
    if (nvn_subpixel_active(k)) {
        k->nspec[2] = 0;
        memset(k->spec_map[2], 0, 4 * sizeof k->spec_map[2][0]);
        memset(k->spec[2], 0, 4 * sizeof k->spec[2][0]);
    }
    k->conservative_raster = k->conservative_dilate = 0;
    if (!st->conservative_raster || k->rasterizer_discard)
        return RL_OK;
    if (!nvn_conservative_control_is_post_snap(st->conservative_control))
        return nvn_vk_stop(r, "conservative raster control 0x%x needs pre-snap coverage", st->conservative_control);
    if (k->polygon != VK_POLYGON_MODE_FILL)
        return nvn_vk_stop(r, "conservative raster polygon mode %u", k->polygon);
    bool generated = st->code[2] || k->mods[2] || k->mods[4] || k->mesh_mode;
    bool triangles = k->topology >= VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST &&
                     k->topology <= VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN;
    bool points = k->topology == VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
    float extra = 0.25f * st->conservative_dilate;
    k->conservative_dilate = st->conservative_dilate;
    uint32_t x = 8 + st->subpixel_x, y = 8 + st->subpixel_y;
    if (g.conservative_raster && x == g.subpixel_bits && y == g.subpixel_bits && g.conservative_base == 0 &&
        extra <= g.conservative_extra_max && (!g.conservative_step || fmodf(extra, g.conservative_step) == 0) &&
        ((!generated && triangles) || g.conservative_points_lines) &&
        ((!generated && !triangles) || !g.conservative_degenerate_triangles) &&
        ((!generated && (points || triangles)) || !g.conservative_degenerate_lines)) {
        k->conservative_raster = 1;
        return RL_OK;
    }
    bool affine = !generated && !k->depth && !k->stencil && k->samples <= 1 && k->mods[1] &&
                  nvn_module_spans(k->mods[0], true, false) && nvn_module_spans(k->mods[1], true, k->bias_enable);
    char why[512];
    size_t at = nvn_subpixel_refusals(r, k, generated, triangles, affine, why, sizeof why);
    if (at)
        return nvn_vk_stop(r, "no exact conservative raster path for grid (%u,%u), dilation %g, topology %u, "
                              "host grid %u, base %g, geometry %u, depth test %u, samples %u; refused by%s",
                           x, y, extra, k->topology, g.subpixel_bits, g.conservative_base, (unsigned)g.geometry_shader,
                           k->depth_test, k->samples, why);
    k->nspec[2] = 4;
    for (uint32_t i = 0; i < 4; ++i)
        k->spec_map[2][i] = (VkSpecializationMapEntry){ i, i * 4, 4 };
    k->spec[2][0] = st->subpixel_x;
    k->spec[2][1] = st->subpixel_y;
    k->spec[2][2] = st->conservative_dilate;
    uint32_t flat;
    const char *flat_why;
    bool plain = !k->last_viewport && !k->depth_clamp && nvn_module_spans(k->mods[0], false, false) &&
                 (!k->mods[1] || nvn_module_spans(k->mods[1], false, false));
    bool flat_spans = !affine && !plain && flat_inputs(k, st, generated, triangles, &flat, &flat_why);
    k->spec[2][3] = k->negative_one_to_one | (affine ? 2u : 0u) | (flat_spans ? 8u : 0u) |
                    (flat_spans && k->provoking_last ? 4u : 0u);
    return RL_OK;
}

void nvn_subpixel_clip(const VkViewport *vp, VkRect2D scissor, VkExtent2D area, int32_t out[4])
{
    float lo[2] = { fminf(vp->x, vp->x + vp->width), fminf(vp->y, vp->y + vp->height) };
    float hi[2] = { fmaxf(vp->x, vp->x + vp->width), fmaxf(vp->y, vp->y + vp->height) };
    int64_t box[4] = { scissor.offset.x, scissor.offset.y, (int64_t)scissor.offset.x + scissor.extent.width,
                       (int64_t)scissor.offset.y + scissor.extent.height };
    int64_t limit[2] = { area.width, area.height };
    for (int a = 0; a < 2; ++a) {
        int64_t from = (int64_t)floorf(lo[a]), to = (int64_t)ceilf(hi[a]);
        from = from > box[a] ? from : box[a];
        to = to < box[a + 2] ? to : box[a + 2];
        from = from > 0 ? from : 0;
        to = to < limit[a] ? to : limit[a];
        box[a] = from;
        box[a + 2] = to;
    }
    bool empty = box[0] >= box[2] || box[1] >= box[3];
    for (int i = 0; i < 4; ++i)
        out[i] = empty ? 0 : (int32_t)box[i];
}

int nvn_subpixel_area(replay *r, const nvn_pipe_key *k, VkExtent2D area, const VkViewport *vp, VkRect2D scissor,
                      int32_t clip[4])
{
    nvn_subpixel_clip(vp, scissor, area, clip);
    bool sub = !nvn_subpixel_flat(k);
    bool x = sub && vp->x != 0, w = sub && vp->width != (float)area.width;
    bool h = sub && fabsf(vp->height) != (float)area.height;
    bool y = sub && vp->y != (vp->height < 0 ? (float)area.height : 0.0f);
    bool big = area.width > 16384 || area.height > 2048;
    if (x || w || h || y || big)
        return nvn_vk_stop(r, "conservative spans require a full viewport up to 16384 x 2048: viewport 0 at %g,%g size %g x %g, "
                              "render area %u x %u; refused by%s%s%s%s%s",
                           vp->x, vp->y, vp->width, vp->height, area.width, area.height, x ? " x" : "", y ? " y" : "",
                           w ? " width" : "", h ? " height" : "", big ? " area-size" : "");
    uint32_t height = area.height, flat = 0;
    if (!nvn_subpixel_flat(k) || !nvn_module_span_flat(k->mods[1], &flat))
        return RL_OK;
    uint32_t rows = (height + 31) / 32, most = nvn_flat_vertices(flat);
    if (2 * rows + 4 > most)
        return nvn_vk_stop(r, "conservative spans with %d flat inputs emit up to %u vertices per invocation, too few "
                              "for a render area height of %u", __builtin_popcount(flat), most, height);
    return RL_OK;
}

/**
 * @brief The flat span geometry program for the inputs at the locations in keep, emitting up to vertices: the other
 * input and output pairs, their decorations, interface entries, loads and stores are dropped. NULL on a malformed
 * module or out of memory.
 */
static uint32_t *flat_spans(uint32_t keep, uint32_t vertices, size_t *words)
{
    size_t n = sizeof flat_geometry / 4;
    const uint32_t *w = flat_geometry;
    uint32_t bound = w[3];
    uint8_t *drop = calloc(bound, 1);
    uint32_t *out = malloc(n * 4);
    bool ok = drop && out;
    for (size_t i = 5; ok && i < n; i += w[i] >> 16) {
        uint32_t len = w[i] >> 16;
        ok = len && i + len <= n;
        if (ok && (w[i] & 0xffff) == 71 && len == 4 && w[i + 2] == 30 && w[i + 1] < bound && w[i + 3] < 32 &&
            !(keep >> w[i + 3] & 1))
            drop[w[i + 1]] = 1;
    }
    size_t at = 5;
    if (ok)
        memcpy(out, w, 5 * 4);
    for (size_t i = 5; ok && i < n; i += w[i] >> 16) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        const uint32_t *p = w + i;
        uint32_t id = op == 71 || op == 62 ? 1u : op == 59 ? 2u : op == 65 || op == 61 ? 3u : 0u;
        bool gone = id && len > id && p[id] < bound && drop[p[id]];
        if (op == 62 && len >= 3 && p[2] < bound && drop[p[2]])
            gone = true;
        if (gone && (op == 65 || op == 61) && p[2] < bound)
            drop[p[2]] = 1;
        if (gone)
            continue;
        if (op == 15 && len >= 4) {
            size_t name = 3;
            while (i + name < i + len && (p[name] >> 24))
                name++;
            name++;
            size_t start = at;
            for (size_t j = 0; j < len; ++j)
                if (j < name || p[j] >= bound || !drop[p[j]])
                    out[at++] = p[j];
            out[start] = (uint32_t)(at - start) << 16 | 15;
            continue;
        }
        memcpy(out + at, p, len * 4);
        if (op == 16 && len == 4 && p[2] == 26)
            out[at + 3] = vertices;
        at += len;
    }
    free(drop);
    if (!ok) {
        free(out);
        return NULL;
    }
    *words = at;
    return out;
}

VkShaderModule nvn_subpixel_shader(const nvn_pipe_key *k)
{
    bool affine = nvn_subpixel_affine(k);
    const uint32_t *code = affine ? affine_geometry : subpixel_geometry;
    size_t bytes = affine ? sizeof affine_geometry : sizeof subpixel_geometry;
    uint32_t *made = NULL, flat;
    if (nvn_subpixel_flat(k)) {
        size_t words = 0;
        made = nvn_module_span_flat(k->mods[1], &flat) ? flat_spans(flat, nvn_flat_vertices(flat), &words) : NULL;
        if (!made)
            return NULL;
        code = made;
        bytes = words * 4;
    }
    rl_spirv_check(code, bytes / 4, "conservative pixel spans");
    VkShaderModuleCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                    .pCode = code,
                                    .codeSize = bytes };
    VkShaderModule shader;
    bool ok = VK(vkCreateShaderModule)(g.dev, &ci, NULL, &shader) == VK_SUCCESS;
    free(made);
    return ok ? shader : NULL;
}
