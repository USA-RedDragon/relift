#version 450
// A one-stage TEV in floats: map 0 times colour 0 times the konst register 0 word (BP-style RGBA8, R in the top
// byte, at register buffer word 0x1200), so the test sees the texture, the vertex colour and the register buffer.
layout(location = 0) in vec4 col;
layout(location = 2) in vec3 tc;
layout(set = 0, binding = 0) readonly buffer Regs { uint w[]; } regs;
layout(set = 0, binding = 1) uniform sampler2D map0;
layout(location = 0) out vec4 o;
vec4 rgba(uint x)
{
    return vec4((x >> 24) & 255u, (x >> 16) & 255u, (x >> 8) & 255u, x & 255u) / 255.0;
}
void main()
{
    o = texture(map0, tc.xy / tc.z) * col * rgba(regs.w[0x1200]);
}
