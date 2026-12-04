#version 450
layout(location = 0) out vec4 v;
void main() {
    float i = float(gl_VertexIndex);
    v = vec4(fract(i * 0.37) * 1.6 - 0.8, fract(i * 0.61) * 1.6 - 0.8, i, i * 0.5);
    gl_Position = vec4(v.xy, 0.0, 1.0);
}
