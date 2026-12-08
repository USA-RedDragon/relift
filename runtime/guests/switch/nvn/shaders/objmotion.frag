#version 450
/**
 * @file objmotion.frag
 * @brief Per-object motion (nvn_objmotion.c): where the visible surface is this draw's (its depth within a few steps
 * of the scene's at the pixel, Longshot's actor-pass idea), the pixel's motion is where the surface point was the
 * frame before, from both clip positions interpolated perspective-correct: render pixels, towards the frame before,
 * the convention of cammotion.comp (scenein's RG16F image). Elsewhere it leaves camera motion.
 */
#extension GL_EXT_samplerless_texture_functions : require

layout(binding = 0) uniform texture2D depth_img;

layout(push_constant) uniform Push {
    uvec2 cur;
    uvec2 prev;
    int first;
    uint capacity;
    ivec2 origin;
    ivec2 size;
    int flags;
} pc;

layout(location = 0) in vec4 now_clip;
layout(location = 1) in vec4 then_clip;
layout(location = 0) out vec2 motion;

const int Y_UP = 2;

void main()
{
    ivec2 g = ivec2(gl_FragCoord.xy);
    float scene = texelFetch(depth_img, pc.origin + g, 0).r;
    if (abs(scene - gl_FragCoord.z) > 4.0 / 65536.0 + abs(scene) * 1e-4)
        discard;
    if (now_clip.w <= 1e-6 || then_clip.w <= 1e-6)
        discard;
    vec2 a = now_clip.xy / now_clip.w, b = then_clip.xy / then_clip.w;
    vec2 d = (b - a) * 0.5 * vec2(pc.size);
    if ((pc.flags & Y_UP) != 0)
        d.y = -d.y;
    if (any(greaterThan(abs(d), vec2(16384.0))))
        discard;
    motion = d;
}
