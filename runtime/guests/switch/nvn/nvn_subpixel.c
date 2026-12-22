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

#include <math.h>
#include <string.h>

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
    if (!g.geometry_shader || generated || !triangles || st->xfb.on ||
        k->viewport_swizzle != NVN_VIEWPORT_SWIZZLE_IDENTITY || k->depth_bounds ||
        (k->depth && k->depth_test) || k->shading_rate || k->has_locations || k->raster_samples || k->samples > 4 ||
        (!affine && (k->last_viewport || k->depth_clamp || !nvn_module_spans(k->mods[0], false, false) ||
                     (k->mods[1] && !nvn_module_spans(k->mods[1], false, false)))))
        return nvn_vk_stop(r, "no exact conservative raster path for grid (%u,%u), dilation %g, topology %u, "
                              "host grid %u, base %g, geometry %u, depth test %u, samples %u",
                           x, y, extra, k->topology, g.subpixel_bits, g.conservative_base, (unsigned)g.geometry_shader,
                           k->depth_test, k->samples);
    k->nspec[2] = 4;
    for (uint32_t i = 0; i < 4; ++i)
        k->spec_map[2][i] = (VkSpecializationMapEntry){ i, i * 4, 4 };
    k->spec[2][0] = st->subpixel_x;
    k->spec[2][1] = st->subpixel_y;
    k->spec[2][2] = st->conservative_dilate;
    k->spec[2][3] = k->negative_one_to_one | (affine ? 2u : 0u);
    return RL_OK;
}

VkShaderModule nvn_subpixel_shader(bool affine)
{
    const uint32_t *code = affine ? affine_geometry : subpixel_geometry;
    size_t bytes = affine ? sizeof affine_geometry : sizeof subpixel_geometry;
    rl_spirv_check(code, bytes / 4, "conservative pixel spans");
    VkShaderModuleCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                    .pCode = code,
                                    .codeSize = bytes };
    VkShaderModule shader;
    return VK(vkCreateShaderModule)(g.dev, &ci, NULL, &shader) == VK_SUCCESS ? shader : NULL;
}
