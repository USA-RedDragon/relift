#version 450
layout(push_constant) uniform Vertices { vec2 xy[3]; } p;
layout(location=0) out vec4 red;
layout(location=1) out vec4 zero;
layout(location=2) out vec4 alpha;
void main()
{
    int index = gl_VertexIndex % 3;
    float provoking = float(index + 1) * (64.0 / 255.0);
    vec2 v = index == 0 ? p.xy[0] : index == 1 ? p.xy[1] : p.xy[2];
    gl_Position = vec4(v, 0.0, 1.0);
    red = vec4(provoking, 0.0, 0.0, 0.0);
    zero = vec4(0.0);
    alpha = vec4(0.0, 0.0, 0.0, provoking);
}
