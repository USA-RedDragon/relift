#version 450
layout(location=0) in vec4 param;
layout(location=0) out vec2 xy;
layout(location=1) out vec2 zw;
layout(location=2) out float count;
layout(location=3) out float depth;
layout(location=1) in vec2 uv;
void main() {
    xy = param.xy + uv.xy;
    zw = param.zw;
    count = 1;
    depth = gl_FragCoord.z;
}
