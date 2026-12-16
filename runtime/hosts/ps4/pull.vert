#version 450
// Vertex pulling for relift's Flipper vertex program (gpus/flipper shader::vertex): position from floats 0..2,
// w = 1; flat output 0 = the triangle number (float 30) | InstanceIndex << 24. Binding 12 (the last binding, so it
// may exceed PSBC's 64-byte table stride); binding 11 stays the fragment programs' PE feedback buffer.
layout(set = 0, binding = 12, std430) readonly buffer Verts { float f[]; } vb;
layout(location = 0) flat out uint tri;
void main()
{
    uint b = uint(gl_VertexIndex) * 32u;
    gl_Position = vec4(vb.f[b], vb.f[b + 1u], vb.f[b + 2u], 1.0);
    tri = (uint(gl_InstanceIndex) << 24) | uint(vb.f[b + 30u]);
}