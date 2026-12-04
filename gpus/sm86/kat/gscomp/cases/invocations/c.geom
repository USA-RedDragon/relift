#version 450
layout(triangles, invocations = 2) in;
layout(line_strip, max_vertices = 2) out;
layout(location = 0) in vec4 v[];
layout(location = 0, xfb_buffer = 0, xfb_stride = 16, xfb_offset = 0) out vec3 a;
layout(location = 1, xfb_buffer = 0, xfb_offset = 12) out float b;
layout(location = 2) out vec4 c;
void main() {
    for (int i = 0; i < 2; i++) {
        int k = (gl_InvocationID + i) % 3;
        a = v[k].xyz;
        b = v[k].w + float(gl_PrimitiveIDIn) * 100.0 + float(gl_InvocationID) * 1000.0;
        c = vec4(0.25 + 0.5 * float(gl_InvocationID), 0.75, 0.25 + 0.25 * float(i), 1.0);
        gl_Position = vec4(v[k].xy, 0.0, 1.0);
        EmitVertex();
    }
    EndPrimitive();
}
