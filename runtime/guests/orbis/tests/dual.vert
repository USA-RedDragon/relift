#version 450
layout(set=0, binding=0, std430) readonly buffer Inputs { vec4 values[]; };
layout(location=0) out vec4 param;
layout(location=1) out vec2 uv;
void main() {
    int index = 2 * (gl_VertexIndex % 3);
    gl_Position = values[index];
    param = values[index + 1];
    uv = param.zw * 2.0 + vec2(1, -1);
    if (gl_VertexIndex == 4) gl_Position.xy += values[6].xy;
}
