#version 450
// Test fixture of relift (MIT).
layout(push_constant) uniform Push {
    vec4 SourceSize;
} params;
layout(std140, set = 0, binding = 0) uniform UBO {
    mat4 MVP;
} global;

#pragma stage vertex
layout(location = 0) in vec4 Position;
layout(location = 1) in vec2 TexCoord;
layout(location = 0) out vec2 vTexCoord;
void main()
{
    gl_Position = global.MVP * Position;
    vTexCoord = TexCoord;
}

#pragma stage fragment
layout(location = 0) in vec2 vTexCoord;
layout(location = 0) out vec4 FragColor;
layout(set = 0, binding = 2) uniform sampler2D Source;
layout(set = 0, binding = 3) uniform sampler2D LUT;

// Pass 1: green and red swapped, blue from the LUT's right texel (0, 0, 1).
void main()
{
    vec4 c = texture(Source, vTexCoord);
    FragColor = vec4(c.g, c.r, texture(LUT, vec2(0.75, 0.5)).b, 1.0);
}
