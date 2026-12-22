/**
 * @file smaa_t2x.glsl
 * @brief SMAA.hlsl's texture interface on the temporal stage (taa.c).
 * The game owns projection jitter. Resample only the difference from the
 * reference two-phase grid (Y down here, Y up in SMAA.hlsl's table).
 */
layout(local_size_x = 8, local_size_y = 8) in;
layout(binding = 0) uniform texture2D color_img;
layout(binding = 2) uniform texture2D motion_img;
layout(binding = 3) uniform texture2D previous_img;
layout(binding = 4, rgba16f) uniform writeonly image2D next_img;
layout(binding = 5) uniform writeonly image2D out_img;
layout(binding = 6) uniform sampler linear_clamp;
layout(binding = 7, std140) uniform Params {
    ivec2 render;
    ivec2 size;
    vec2 jitter;
    vec2 motion_scale;
    vec2 motion_jitter;
    float min_alpha;
    float variance_gamma;
    int flags;
    float stops;
    int phase;
    float threshold;
    int max_search_steps;
    int max_search_steps_diag;
    int corner_rounding;
} pc;
layout(binding = 8, rgba8) uniform image2D edges;
layout(binding = 9, rgba8) uniform image2D weights;
layout(binding = 10, std430) readonly buffer Tables { uint lookup[]; };

const int RESET = 1, HDR = 2, MOTION_DISPLAY = 8;
const int TEX_COLOR = 0, TEX_EDGES = 1, TEX_BLEND = 2, TEX_AREA = 3, TEX_SEARCH = 4;
const int TEX_MOTION = 5, TEX_CURRENT = 6, TEX_PREVIOUS = 7;
const ivec2 AREA_SIZE = ivec2(160, 560), SEARCH_SIZE = ivec2(64, 16);
vec4 current;

ivec2 tex_size(int tex) { return tex == TEX_AREA ? AREA_SIZE : tex == TEX_SEARCH ? SEARCH_SIZE : pc.size; }

vec2 source_uv(vec2 uv)
{
    return uv + pc.jitter / pc.render - vec2(pc.phase == 1 ? 0.25 : -0.25) / pc.size;
}

vec3 sample_color(vec2 p)
{
    p = clamp(p, vec2(0.5), vec2(pc.render) - 0.5);
    return textureLod(sampler2D(color_img, linear_clamp), p / textureSize(color_img, 0), 0).rgb;
}

/** @brief Four Catmull-Rom taps as three linear samples (the two positive centre weights combine). */
vec3 cubic(float p, out vec3 pos)
{
    float c = floor(p - 0.5) + 0.5;
    float f = p - c;
    float l = -0.5 * f * (1.0 - f) * (1.0 - f);
    float r = -0.5 * f * f * (1.0 - f);
    float m = 1.0 - l - r;
    float b = f * (0.5 + f * (2.0 - 1.5 * f));
    pos = vec3(c - 1.0, c + b / m, c + 2.0);
    return vec3(l, m, r);
}

/** @brief At non-native sizes bilinear suppresses fine detail before SMAA sees it. Reconstruct a tile once,
 * including the two-pixel edge-detection halo, and apply SMAA's linear samples on that grid. */
shared vec3 tile[144];
ivec2 tile_origin() { return ivec2(gl_WorkGroupID.xy) * 8 - 2; }

void prepare_color()
{
    for (int i = int(gl_LocalInvocationIndex); i < 144; i += 64) {
        ivec2 q = clamp(tile_origin() + ivec2(i % 12, i / 12), ivec2(0), pc.size - 1);
        vec2 p = source_uv((vec2(q) + 0.5) / pc.size) * pc.render;
        vec3 c = vec3(0.0);
        if (all(equal(pc.render, pc.size))) {
            c = sample_color(p);
        } else {
            vec3 x, y;
            vec3 wx = cubic(p.x, x), wy = cubic(p.y, y);
            for (int j = 0; j < 3; j++)
                for (int k = 0; k < 3; k++)
                    c += sample_color(vec2(x[k], y[j])) * (wx[k] * wy[j]);
            c = max(c, vec3(0.0));
        }
        if ((pc.flags & HDR) != 0)
            c /= 1.0 + max(c.r, max(c.g, c.b));
        tile[i] = c;
    }
    barrier();
}

vec4 color_at(ivec2 p)
{
    ivec2 q = clamp(p - tile_origin(), ivec2(0), ivec2(11));
    return vec4(tile[q.y * 12 + q.x], 1.0);
}

vec4 tex_fetch(int tex, ivec2 p)
{
    ivec2 size = tex_size(tex);
    p = clamp(p, ivec2(0), size - 1);
    int i = p.y * size.x + p.x;
    if (tex == TEX_EDGES)
        return imageLoad(edges, p);
    if (tex == TEX_BLEND)
        return imageLoad(weights, p);
    if (tex == TEX_AREA)
        return unpackUnorm4x8(lookup[i >> 1] >> ((i & 1) * 16));
    if (tex == TEX_SEARCH)
        return unpackUnorm4x8(lookup[160 * 560 / 2 + (i >> 2)] >> ((i & 3) * 8));
    vec2 uv = (vec2(p) + 0.5) / pc.size;
    if (tex == TEX_MOTION) {
        ivec2 s = (pc.flags & MOTION_DISPLAY) != 0 ? pc.size : pc.render;
        ivec2 q = clamp(ivec2(floor(source_uv(uv) * s)), ivec2(0), s - 1);
        vec2 mv = texelFetch(motion_img, q, 0).xy * pc.motion_scale - pc.motion_jitter;
        return vec4(-mv, 0.0, 0.0);
    }
    return color_at(p);
}

vec4 tex_point(int tex, vec2 uv)
{
    if (tex == TEX_CURRENT)
        return current;
    if (tex == TEX_PREVIOUS) {
        if (any(lessThan(uv, vec2(0.0))) || any(greaterThanEqual(uv, vec2(1.0))))
            return current;
        return texelFetch(previous_img, ivec2(floor(uv * pc.size)), 0);
    }
    return tex_fetch(tex, ivec2(floor(uv * tex_size(tex))));
}

vec4 tex_linear(int tex, vec2 uv)
{
    vec2 p = uv * tex_size(tex) - 0.5;
    ivec2 i = ivec2(floor(p));
    vec2 f = fract(p);
    return mix(mix(tex_fetch(tex, i), tex_fetch(tex, i + ivec2(1, 0)), f.x),
               mix(tex_fetch(tex, i + ivec2(0, 1)), tex_fetch(tex, i + ivec2(1, 1)), f.x), f.y);
}
