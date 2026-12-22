#version 450
// relift's own scanlines look (MIT, part of relift). Each row of the picture becomes a bright line that fades
// toward the row's edges; columns stay sharp.

layout(push_constant) uniform Push {
    vec4 SourceSize;
    vec4 OutputSize;
    float STRENGTH;
} params;

#pragma parameter STRENGTH "Scanline strength" 0.4 0.0 1.0 0.05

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

void main()
{
    vec2 pos = vTexCoord * params.SourceSize.xy;
    vec2 texel = (floor(pos) + 0.5) * params.SourceSize.zw;
    vec3 c = texture(Source, texel).rgb;
    float line = 0.5 + 0.5 * cos(6.28318530718 * (pos.y - floor(pos.y) - 0.5));
    float w = mix(1.0 - params.STRENGTH, 1.0, line) * (1.0 + 0.5 * params.STRENGTH);
    FragColor = vec4(clamp(c * w, 0.0, 1.0), 1.0);
}
