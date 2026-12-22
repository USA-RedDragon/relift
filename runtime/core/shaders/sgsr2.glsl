/** @brief The parts of taa.c's cb_taa used by both Snapdragon GSR 2 passes. */
#extension GL_EXT_samplerless_texture_functions : require
layout(local_size_x = 8, local_size_y = 8) in;
layout(binding = 6) uniform sampler clamp_sampler;
layout(binding = 7, std140) uniform Params {
    ivec2 render;
    ivec2 display;
    vec2 jitter;
    vec2 motion_scale;
    vec2 motion_jitter;
    layout(offset = 48) int flags;
    layout(offset = 56) float exposure;
} pc;
const int RESET = 1;
const int INVERTED = 4;
const int MOTION_DISPLAY = 8;
