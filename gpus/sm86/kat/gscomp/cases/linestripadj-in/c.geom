#version 450
layout(lines_adjacency) in;
layout(points, max_vertices = 1) out;
layout(location = 0) in vec4 v[];
layout(location = 0, xfb_buffer = 0, xfb_stride = 16, xfb_offset = 0) out vec3 a;
layout(location = 1, xfb_buffer = 0, xfb_offset = 12) out float b;
layout(location = 2) out vec4 c;
void put(int i, float t) {
    a = v[i].xyz + vec3(t, 0.0, 0.0);
    b = v[i].w + float(gl_PrimitiveIDIn) * 100.0 + float(gl_InvocationID) * 1000.0;
    c = vec4(0.25 + 0.75 * fract(v[i].z * 0.173), 0.5 + 0.5 * fract(v[i].z * 0.311), 0.25 + 0.25 * t, 1.0);
    gl_Position = vec4(v[i].xy + vec2(t * 0.05, 0.0), 0.0, 1.0);
    gl_PointSize = 4.0;
}
void main() {
    a = (v[0].xyz * 1.0 + v[1].xyz * 2.0 + v[2].xyz * 3.0 + v[3].xyz * 4.0) / 10.0;
    b = float(gl_PrimitiveIDIn);
    c = vec4(0.5, 1.0, 0.25, 1.0);
    gl_Position = vec4(a.xy, 0.0, 1.0);
    gl_PointSize = 4.0;
    EmitVertex();
}
