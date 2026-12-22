#version 450
#pragma parameter GAIN "Red gain" 1.0 0.0 1.0 0.25
layout(push_constant) uniform Push { uint FrameCount; float GAIN; } params;
layout(std140, set = 0, binding = 0) uniform UBO { mat4 MVP; } global;
#pragma stage vertex
layout(location = 0) in vec4 Position;
layout(location = 1) in vec2 TexCoord;
layout(location = 0) out vec2 uv;
void main() {
    gl_Position = global.MVP * Position;
    uv = TexCoord;
}
#pragma stage fragment
layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 color;
layout(set = 0, binding = 1) uniform sampler2D Source;
void main() {
    color = vec4(texture(Source, uv).r * params.GAIN, float(params.FrameCount) / 16., 0., 1.);
}
