#version 450
layout(location=0) in vec4 param;
layout(location=0) out vec4 result;
void main() {
    result = vec4(unpackHalf2x16(packHalf2x16(param.xy)), unpackHalf2x16(packHalf2x16(param.zw)));
}
