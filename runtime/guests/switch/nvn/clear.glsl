#version 450
// A full-screen triangle for masked clears. The target selects the numeric
// type of the same 16 bytes that an unmasked VkClearColorValue receives.
#ifdef COLOR
layout(push_constant) uniform Clear { COLOR value; } pc;
layout(location = 0) out COLOR color;
void main() { color = pc.value; }
#else
void main() {
    vec2 p = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
#endif
