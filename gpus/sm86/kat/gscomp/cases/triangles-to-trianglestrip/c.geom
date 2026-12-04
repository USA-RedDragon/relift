#version 450
layout(triangles) in;
layout(triangle_strip, max_vertices = 7) out;
layout(location = 0) in vec4 v[];
layout(location = 0, xfb_buffer = 0, xfb_stride = 16, xfb_offset = 0) out vec3 a;
layout(location = 1, xfb_buffer = 0, xfb_offset = 12) out float b;
layout(location = 2) out vec4 c;
void put(int i, float t) {
    a = v[i].xyz + vec3(t, 0.0, 0.0);
    b = v[i].w + float(gl_PrimitiveIDIn) * 100.0 + float(gl_InvocationID) * 1000.0;
    c = vec4(0.25 + 0.75 * fract(v[i].z * 0.173), 0.5 + 0.5 * fract(v[i].z * 0.311), 0.25 + 0.25 * t, 1.0);
    gl_Position = vec4(v[i].xy + vec2(t * 0.05, 0.0), 0.0, 1.0);
}
void main() {
    put(0, 0.0); EmitVertex(); put(1, 0.0); EmitVertex(); put(2, 0.0); EmitVertex(); put(0, 2.0); EmitVertex(); EndPrimitive();
    put(1, 4.0); EmitVertex(); put(2, 4.0); EmitVertex(); put(0, 4.0); EmitVertex();
}
