#version 450
// A pass-through vertex program with gpus/flipper's interface: the position at location 0, colour 0 at
// location 2, texture coordinate 0 at location 4; colour 0 out at location 0, texture coordinate 0 out at 2.
// Clip y points up, as the generator's does. Rebuild gxvk_spv.h with make_spv.sh.
layout(location = 0) in vec3 pos;
layout(location = 2) in vec4 col;
layout(location = 4) in vec2 uv;
layout(set = 0, binding = 0) readonly buffer Regs { uint w[]; } regs;
layout(location = 0) out vec4 ocol;
layout(location = 2) out vec3 otc;
void main()
{
    gl_Position = vec4(pos, 1.0);
    ocol = col;
    otc = vec3(uv, 1.0);
}
