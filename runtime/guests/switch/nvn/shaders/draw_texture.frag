#version 450
#extension GL_EXT_nonuniform_qualifier : require
layout(push_constant) uniform Rectangle {
    vec4 dst;
    vec4 src;
    uint image_slot;
    uint sampler_slot;
} rect;
layout(set = 2, binding = 0) uniform sampler samplers[];
layout(set = 2, binding = 2) uniform texture2D textures[];
layout(location = 0) in vec2 uv_texel;
layout(location = 0) out vec4 color;
void main() {
    vec2 extent = vec2(textureSize(sampler2D(textures[rect.image_slot], samplers[rect.sampler_slot]), 0));
    color = textureLod(sampler2D(textures[rect.image_slot], samplers[rect.sampler_slot]), uv_texel / extent, 0.0);
}
