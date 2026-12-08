#version 450
/**
 * @file objmotion.vert
 * @brief Per-object motion (nvn_objmotion.c): one vertex of a game draw, at its clip position this frame and the
 * frame before, read from the position capture records (gpus/nv io::poscap: 16 bytes a vertex, record index
 * vertex index - first) the variant of the game's own vertex program wrote. Draws the triangle where it is now.
 */
#extension GL_EXT_buffer_reference : require
#extension GL_EXT_buffer_reference_uvec2 : require

layout(buffer_reference, std430, buffer_reference_align = 16) readonly buffer Records {
    vec4 pos[];
};

layout(push_constant) uniform Push {
    uvec2 cur;
    uvec2 prev;
    int first;
    uint capacity;
    ivec2 origin;
    ivec2 size;
    int flags;
} pc;

layout(location = 0) out vec4 now_clip;
layout(location = 1) out vec4 then_clip;

void main()
{
    uint i = uint(gl_VertexIndex - pc.first);
    vec4 a = vec4(0.0, 0.0, 0.0, 1.0), b = a;
    if (i < pc.capacity) {
        a = Records(pc.cur).pos[i];
        b = Records(pc.prev).pos[i];
    }
    now_clip = a;
    then_clip = b;
    gl_Position = a;
}
