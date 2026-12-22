#version 450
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
layout(set = 0, binding = 1) uniform sampler2D Tinted;
layout(set = 0, binding = 2) uniform sampler2D OriginalHistory1;
layout(set = 0, binding = 3) uniform sampler2D PassFeedback0;
layout(set = 0, binding = 4) uniform sampler2D Source;
void main() {
    // Check the actual framebuffer extents, not just the size uniforms.
    bool correct = textureSize(Tinted, 0) == ivec2(8, 5) && textureSize(Source, 0) == ivec2(6, 8);
    color = vec4(texture(Tinted, uv).r, texture(OriginalHistory1, uv).r,
                 texture(PassFeedback0, uv).g, correct ? 1. : 0.);
}
