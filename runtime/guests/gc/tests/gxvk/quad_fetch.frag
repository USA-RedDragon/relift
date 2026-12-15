#version 450
// The framebuffer-fetch EFB (RLFL_PE_FETCH): colour and depth words are colour attachments 0 and 1, also input
// attachments 0 and 1 at bindings 9 and 10 (read here only to keep the interface the generated programs have).
// A one-stage TEV in floats, standing in for gpus/flipper's programs: map 0 times colour 0 times the konst register 0
// word (BP-style RGBA8, R in the top byte, at register buffer word 0x1200), so the test sees the texture, the vertex
// colour and the register buffer. It stores that colour in the EFB's RGB8 word and its depth (z * (2^24 - 1)) in the
// depth word, as the generated programs' pixel engine does with blending, z test and dither off.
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
layout(input_attachment_index = 0, set = 0, binding = 9) uniform usubpassInput efb_c;
layout(input_attachment_index = 1, set = 0, binding = 10) uniform usubpassInput efb_z;
layout(location = 0) out uint oc;
layout(location = 1) out uint oz;
void main()
{
    uvec2 w = words();
    oc = w.x;
    if (regs.w[0x1201] != 0u)
        oc = (oc + subpassLoad(efb_c).x) >> 1;
    oz = w.y | (subpassLoad(efb_z).x & 0u);
}
