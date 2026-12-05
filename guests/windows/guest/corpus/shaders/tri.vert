#version 450
layout(location = 0) out vec4 c;
void main() {
    vec2 pos[3] = vec2[](vec2(-0.75, -0.75), vec2(0.0, 0.75), vec2(0.75, -0.75));
    vec4 col[3] = vec4[](vec4(1, 0, 0, 1), vec4(1, 0, 0, 1), vec4(1, 0, 0, 1));
    gl_Position = vec4(pos[gl_VertexIndex], 0, 1);
    c = col[gl_VertexIndex];
}
