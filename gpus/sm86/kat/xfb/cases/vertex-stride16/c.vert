#version 450
// A capturing vertex program: generic 0 x, y, z and generic 1 x (stride 16), with no geometry program.
layout(location = 0, xfb_buffer = 0, xfb_stride = 16, xfb_offset = 0) out vec3 a;
layout(location = 1, xfb_buffer = 0, xfb_offset = 12) out float b;
layout(location = 2) out vec2 uncaptured;
void main() {
    float i = float(gl_VertexIndex);
    vec4 v = vec4(i * 0.0625 - 0.5, 0.25 - i * 0.125, i, i * 0.5);
    a = v.xyz * 0.5 + vec3(0.25);
    b = v.w - v.x;
    uncaptured = v.zw;
    gl_Position = v;
}
