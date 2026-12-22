#version 450
// The EFB as storage images (RLFL_PE_INTERLOCK and RLFL_PE_ORDERED): colour words at binding 9, depth words at 10.
// A one-stage TEV in floats, standing in for gpus/flipper's programs: map 0 times colour 0 times the konst register 0
// word (BP-style RGBA8, R in the top byte, at register buffer word 0x1200), so the test sees the texture, the vertex
// colour and the register buffer. It stores that colour in the EFB's RGB8 word and its depth (z * (2^24 - 1)) in the
// depth word, as the generated programs' pixel engine does with blending, z test and dither off.
// Built twice: with INTERLOCK defined, the EFB access sits inside a pixel interlock in primitive order, as the
// generated programs' does under RLFL_PE_INTERLOCK; without it, the renderer's barriers order it (RLFL_PE_ORDERED).
#ifdef INTERLOCK
#extension GL_ARB_fragment_shader_interlock : require
layout(pixel_interlock_ordered) in;
#endif
layout(location = 0) in vec4 col;
layout(location = 2) in vec3 tc;
layout(set = 0, binding = 0) readonly buffer Regs { uint w[]; } regs;
layout(set = 0, binding = 1) uniform sampler2D map0;
vec4 rgba(uint x)
{
    return vec4((x >> 24) & 255u, (x >> 16) & 255u, (x >> 8) & 255u, x & 255u) / 255.0;
}
uvec2 words()
{
    uvec4 c = uvec4(round(clamp(texture(map0, tc.xy / tc.z) * col * rgba(regs.w[0x1200]), 0.0, 1.0) * 255.0));
    return uvec2(c.r << 16 | c.g << 8 | c.b, uint(gl_FragCoord.z * 16777215.0));
}
#ifdef INTERLOCK
// Coherent, as the generated programs' are: reads see the writes the interlock orders before them.
layout(set = 0, binding = 9, r32ui) coherent uniform uimage2D efb_c;
layout(set = 0, binding = 10, r32ui) coherent uniform uimage2D efb_z;
#else
layout(set = 0, binding = 9, r32ui) uniform uimage2D efb_c;
layout(set = 0, binding = 10, r32ui) uniform uimage2D efb_z;
#endif
layout(constant_id = 2) const uint samples = 1;
void main()
{
    uvec2 w = words();
#ifdef INTERLOCK
    beginInvocationInterlockARB();
#endif
    if (regs.w[0x1201] != 0u)
        w.x = (w.x + imageLoad(efb_c, ivec2(gl_FragCoord.xy)).x) >> 1;
    uint mask = samples == 1 ? 1u : uint(gl_SampleMaskIn[0]);
    for (uint i = 0; i < samples; i++) {
        if ((mask & (1u << i)) != 0u) {
            ivec2 at = ivec2(gl_FragCoord.xy) + ivec2(i * 640, 0);
            imageStore(efb_c, at, uvec4(w.x));
            imageStore(efb_z, at, uvec4(w.y));
        }
    }
#ifdef INTERLOCK
    endInvocationInterlockARB();
#endif
}
