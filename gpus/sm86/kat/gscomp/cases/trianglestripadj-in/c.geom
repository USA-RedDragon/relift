#version 450
layout(triangles_adjacency) in;
layout(points, max_vertices = 1) out;
layout(location = 0) in vec4 v[];
layout(location = 0, xfb_buffer = 0, xfb_stride = 16, xfb_offset = 0) out vec3 a;
layout(location = 1, xfb_buffer = 0, xfb_offset = 12) out float b;
layout(location = 2) out vec4 c;
void main() {
    float code = 0.0;
    for (int i = 5; i >= 0; i--) code = code * 16.0 + v[i].z;
    a = vec3(code, 0.0, 0.0);
    b = float(gl_PrimitiveIDIn);
    c = vec4(0.25, 0.5, 1.0, 1.0);
    gl_Position = vec4(fract(code * 0.001) * 1.6 - 0.8, fract(code * 0.00037) * 1.6 - 0.8, 0.0, 1.0);
    gl_PointSize = 4.0;
    EmitVertex();
}
