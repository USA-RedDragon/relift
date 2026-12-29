#version 450
layout(location = 0) out vec4 param0;
layout(location = 1) out vec4 param1;
void main() {
    const vec2 points[4] = vec2[](vec2(-.5, -.5), vec2(.5, -.5), vec2(-.5, .5), vec2(.5, .5));
    gl_Position = vec4(points[gl_VertexIndex], 0, 1);
    param0 = vec4(.5, .5, 1, 1);
    param1 = vec4(.5, .5, 1, 1);
}
