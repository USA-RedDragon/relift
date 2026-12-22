#version 450
layout(push_constant) uniform Rectangle {
    vec4 dst;
    vec4 src;
    uint image_slot;
    uint sampler_slot;
} rect;
layout(location = 0) out vec2 uv_texel;
void main() {
    vec2 corner = vec2(gl_VertexIndex & 1, gl_VertexIndex >> 1);
    gl_Position = vec4(mix(rect.dst.xy, rect.dst.zw, corner), 0.0, 1.0);
    uv_texel = mix(rect.src.xy, rect.src.zw, corner);
}
