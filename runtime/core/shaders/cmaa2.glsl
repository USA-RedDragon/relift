/**
 * @file cmaa2.glsl
 * @brief What the four passes of CMAA2 (cmaa2_*.comp) share: the buffers, the push constants and the helpers of
 * Intel's CMAA2.hlsl (runtime/third_party/cmaa2), version 2.3, in the configuration relift runs it in: color
 * edge detection by log-free luma (CMAA2_EDGE_DETECTION_LUMA_PATH 1), the HIGH preset, no MSAA, no HDR range,
 * edges packed two to a byte, deferred blends collected in shared memory, and an R8G8B8A8 destination written
 * through an untyped store with the sRGB conversion done in the shader (CMAA2_UAV_STORE_TYPED 0,
 * CMAA2_UAV_STORE_CONVERT_TO_SRGB 1, CMAA2_UAV_STORE_UNTYPED_FORMAT 1).
 *
 * This is a port, not a rewrite: the names, the constants and the order of the arithmetic follow CMAA2.hlsl
 * function by function. The deliberate differences, all forced by the pipeline's buffers:
 *  - the pictures are one RGBA8 word per pixel in display (sRGB) encoding, so a color is decoded to linear when
 *    loaded, which is what the original's sRGB view of its input does, and encoded when stored;
 *  - a pixel outside the picture reads as the nearest pixel inside it (the other passes of the pipeline do the
 *    same) where the original's Load returns black, so the picture's border is not an edge;
 *  - every write to a texture or list past its size is dropped by an explicit test, as Direct3D drops it;
 *  - the destination keeps the alpha byte of the source pixel.
 * Pictures are buffers of one RGBA8 word per pixel (red in the low byte), rows packed, row 0 at the top.
 */

layout(std430, set = 0, binding = 0) readonly buffer ColorIn { uint color_in[]; };
layout(std430, set = 0, binding = 1) buffer ColorOut { uint color_out[]; };
/** @brief g_workingEdges: one byte per two pixels (CMAA_PACK_SINGLE_SAMPLE_EDGE_TO_HALF_WIDTH), one word each. */
layout(std430, set = 0, binding = 2) buffer Edges { uint edges_tex[]; };
/** @brief g_workingDeferredBlendItemListHeads: one word per 2x2 quad. */
layout(std430, set = 0, binding = 3) buffer Heads { uint heads_tex[]; };
/** @brief g_workingShapeCandidates. */
layout(std430, set = 0, binding = 6) buffer Candidates { uint shape_candidates[]; };
/** @brief g_workingDeferredBlendLocationList. */
layout(std430, set = 0, binding = 7) buffer Locations { uint blend_locations[]; };
/** @brief g_workingDeferredBlendItemList. */
layout(std430, set = 0, binding = 8) buffer Items { uvec2 blend_items[]; };
/**
 * @brief g_workingControlBuffer (words 0 to 15) and g_workingExecuteIndirectBuffer (words 16 to 18, the
 * VkDispatchIndirectCommand).
 */
layout(std430, set = 0, binding = 9) buffer Control { uint control[]; };

/** @brief The picture size (post.c fills it; the rest of the pipeline's push constants are unused here). */
layout(push_constant) uniform Params {
    ivec2 size;
    float threshold;
    int max_search_steps;
    int max_search_steps_diag;
    int corner_rounding;
    vec4 g[5];
} pc;

const uint CMAA2_CS_INPUT_KERNEL_SIZE_X = 16u;
const uint CMAA2_CS_INPUT_KERNEL_SIZE_Y = 16u;
const uint CMAA2_CS_OUTPUT_KERNEL_SIZE_X = CMAA2_CS_INPUT_KERNEL_SIZE_X - 2u;
const uint CMAA2_CS_OUTPUT_KERNEL_SIZE_Y = CMAA2_CS_INPUT_KERNEL_SIZE_Y - 2u;
const uint CMAA2_PROCESS_CANDIDATES_NUM_THREADS = 128u;
const uint CMAA2_DEFERRED_APPLY_NUM_THREADS = 32u;
const uint CMAA2_BLEND_ITEM_SLM_SIZE = 768u;

/** @brief CMAA2_STATIC_QUALITY_PRESET 2 (HIGH). */
const float g_CMAA2_EdgeThreshold = 0.07;
const float g_CMAA2_LocalContrastAdaptationAmount = 0.10;
const float g_CMAA2_SimpleShapeBlurinessAmount = 0.10;
const uint c_maxLineLength = 86u;
const float c_symmetryCorrectionOffset = 0.22;
const float c_dampeningEffect = 0.15;

/** @brief HLSL's % on floats (fmod: the sign of the dividend). */
float fmod2(float x) { return x - 2.0 * trunc(x / 2.0); }

/** @brief A float to an unsigned integer the way Direct3D converts it: truncated, negatives and NaN to 0. */
uint f2u(float v) { return v > 0.0 ? uint(v) : 0u; }
uvec2 f2u(vec2 v) { return uvec2(f2u(v.x), f2u(v.y)); }

/** @brief The size of g_workingEdges: half the picture's width, rounded up. */
uint edges_stride() { return uint(pc.size.x + 1) / 2u; }
uint heads_stride() { return uint(pc.size.x + 1) / 2u; }

///////////////////////////////////////////////////////////////////////////////////////////////////////////
// encoding/decoding of various data such as edges
///////////////////////////////////////////////////////////////////////////////////////////////////////////
// how .rgba channels from the edge texture maps to pixel edges:
//
//                   A - 0x08               (A - there's an edge between us and a pixel above us)
//              |---------|                 (R - there's an edge between us and a pixel to the right)
//              |         |                 (G - there's an edge between us and a pixel at the bottom)
//     0x04 - B |  pixel  | R - 0x01        (B - there's an edge between us and a pixel to the left)
//              |         |
//              |_________|
//                   G - 0x02
uint PackEdges(vec4 edges) { return uint(dot(edges, vec4(1.0, 2.0, 4.0, 8.0))); }

vec4 UnpackEdgesFlt(uint value)
{
    vec4 ret;
    ret.x = (value & 0x01u) != 0u ? 1.0 : 0.0;
    ret.y = (value & 0x02u) != 0u ? 1.0 : 0.0;
    ret.z = (value & 0x04u) != 0u ? 1.0 : 0.0;
    ret.w = (value & 0x08u) != 0u ? 1.0 : 0.0;
    return ret;
}

///////////////////////////////////////////////////////////////////////////////////////////////////////////
// source color & color conversion helpers
///////////////////////////////////////////////////////////////////////////////////////////////////////////

/** @brief The sRGB electro-optical transfer function: an 8-bit display value to linear. */
float SRGB_to_LINEAR(float c) { return c <= 0.04045 ? c / 12.92 : pow((c + 0.055) / 1.055, 2.4); }

/** @brief LoadSourceColor: the linear color of a pixel of the source picture. */
vec3 LoadSourceColor(ivec2 pixelPos, ivec2 offset)
{
    ivec2 p = clamp(pixelPos + offset, ivec2(0), pc.size - 1);
    uint w = color_in[p.y * pc.size.x + p.x];
    vec3 c = vec3(float(w & 0xffu), float((w >> 8) & 0xffu), float((w >> 16) & 0xffu)) / 255.0;
    return vec3(SRGB_to_LINEAR(c.x), SRGB_to_LINEAR(c.y), SRGB_to_LINEAR(c.z));
}
vec3 LoadSourceColor(uvec2 pixelPos, ivec2 offset)
{
    return LoadSourceColor(ivec2(min(pixelPos, uvec2(65535u))), offset);
}

// R11G11B10 conversion code (Pack_R11G11B10_E4_FLOAT and its inverse) from Miniengine's
// PixelPacking_R11G11B10.hlsli, Copyright (c) Microsoft, MIT license, Developed by Minigraph, Author: James
// Stanard, as CMAA2.hlsl includes it. f32tof16 and f16tof32 are packHalf2x16 and unpackHalf2x16.
uint f32tof16(float f) { return packHalf2x16(vec2(f, 0.0)) & 0xffffu; }
float f16tof32(uint h) { return unpackHalf2x16(h & 0xffffu).x; }

uint Pack_R11G11B10_E4_FLOAT(vec3 rgb)
{
    // Clamp to [0.0, 2.0).  The magic number is 1.FFFFF x 2^0.
    rgb = clamp(rgb, vec3(0.0), vec3(uintBitsToFloat(0x3FFFFFFFu)));
    uint r = ((f32tof16(rgb.r) + 4u) >> 3) & 0x000007FFu;
    uint g = ((f32tof16(rgb.g) + 4u) << 8) & 0x003FF800u;
    uint b = ((f32tof16(rgb.b) + 8u) << 18) & 0xFFC00000u;
    return r | g | b;
}

vec3 Unpack_R11G11B10_E4_FLOAT(uint rgb)
{
    float r = f16tof32((rgb << 3) & 0x3FF8u);
    float g = f16tof32((rgb >> 8) & 0x3FF8u);
    float b = f16tof32((rgb >> 18) & 0x3FF0u);
    return vec3(r, g, b);
}

vec3 InternalUnpackColor(uint packedColor) { return Unpack_R11G11B10_E4_FLOAT(packedColor); }
uint InternalPackColor(vec3 color) { return Pack_R11G11B10_E4_FLOAT(color); }

/** @brief A word of the control buffer's counters. */
const uint CTL_CANDIDATES = 4u, CTL_PROCESS_COUNT = 3u, CTL_LOCATIONS = 8u, CTL_ITEMS = 12u, CTL_INDIRECT = 16u;

void StoreColorSample(uvec2 pixelPos, vec3 color, bool isComplexShape)
{
    uint counterIndex = atomicAdd(control[CTL_ITEMS], 1u);

    // quad coordinates
    uvec2 quadPos = pixelPos / uvec2(2u, 2u);
    // 2x2 inter-quad coordinates
    uint offsetXY = (pixelPos.y % 2u) * 2u + (pixelPos.x % 2u);
    // encode item-specific info: {2 bits for 2x2 quad location}, {3 bits for MSAA sample index}, {1 bit for
    // isComplexShape flag}, {26 bits left for address (index)}
    uint header = (offsetXY << 30) | (0u << 27) | ((isComplexShape ? 1u : 0u) << 26);

    uint counterIndexWithHeader = counterIndex | header;

    uint heads = quadPos.y * heads_stride() + quadPos.x;
    uint originalIndex = 0u;
    if (quadPos.x < heads_stride() && quadPos.y < uint(pc.size.y + 1) / 2u)
        originalIndex = atomicExchange(heads_tex[heads], counterIndexWithHeader);
    if (counterIndex < uint(blend_items.length()))
        blend_items[counterIndex] = uvec2(originalIndex, InternalPackColor(color));

    // First one added?
    if (originalIndex == 0xFFFFFFFFu) {
        // Make a list of all edge pixels - these cover all potential pixels where AA is applied.
        uint edgeListCounter = atomicAdd(control[CTL_LOCATIONS], 1u);
        if (edgeListCounter < uint(blend_locations.length()))
            blend_locations[edgeListCounter] = (quadPos.x << 16) | quadPos.y;
    }
}

///////////////////////////////////////////////////////////////////////////////////////////////////////////
// Untyped UAV store packing & sRGB conversion helpers
///////////////////////////////////////////////////////////////////////////////////////////////////////////
float LINEAR_to_SRGB(float val)
{
    if (val < 0.0031308)
        val *= 12.92;
    else
        val = 1.055 * pow(abs(val), 1.0 / 2.4) - 0.055;
    return val;
}
vec3 LINEAR_to_SRGB(vec3 val) { return vec3(LINEAR_to_SRGB(val.x), LINEAR_to_SRGB(val.y), LINEAR_to_SRGB(val.z)); }

uint FLOAT4_to_R8G8B8A8_UNORM(vec4 unpackedInput)
{
    return (uint(clamp(unpackedInput.x, 0.0, 1.0) * 255.0 + 0.5)) |
           (uint(clamp(unpackedInput.y, 0.0, 1.0) * 255.0 + 0.5) << 8) |
           (uint(clamp(unpackedInput.z, 0.0, 1.0) * 255.0 + 0.5) << 16) |
           (uint(clamp(unpackedInput.w, 0.0, 1.0) * 255.0 + 0.5) << 24);
}

void FinalUAVStore(uvec2 pixelPos, vec3 color)
{
    color = LINEAR_to_SRGB(color);
    if (pixelPos.x >= uint(pc.size.x) || pixelPos.y >= uint(pc.size.y))
        return;
    uint at = pixelPos.y * uint(pc.size.x) + pixelPos.x;
    // The original writes alpha 0; the picture keeps its own.
    color_out[at] = (FLOAT4_to_R8G8B8A8_UNORM(vec4(color, 0.0)) & 0x00ffffffu) | (color_in[at] & 0xff000000u);
}

///////////////////////////////////////////////////////////////////////////////////////////////////////////
// Edge detection and local contrast adaptation helpers
///////////////////////////////////////////////////////////////////////////////////////////////////////////
float GetActualEdgeThreshold() { return g_CMAA2_EdgeThreshold; }

// color -> log luma-for-edges conversion
float RGBToLumaForEdges(vec3 linearRGB)
{
    // this is what original FXAA (and consequently CMAA2) use by default - these coefficients correspond to
    // Rec. 601 and those should be used on gamma-compressed components
    float luma = dot(sqrt(linearRGB.rgb), vec3(0.299, 0.587, 0.114));
    return luma;
}

vec2 ComputeEdgeLuma(int x, int y, float pixelLumas[3 * 3 - 1])
{
    vec2 temp;
    temp.x = abs(pixelLumas[x + y * 3] - pixelLumas[x + 1 + y * 3]);
    temp.y = abs(pixelLumas[x + y * 3] - pixelLumas[x + (y + 1) * 3]);
    return temp;
}

float ComputeLocalContrastV(int x, int y, in vec2 neighbourhood[4][4])
{
    // new, small kernel 4-connecting-edges-only local contrast adaptation
    return max(max(neighbourhood[x + 1][y + 0].y, neighbourhood[x + 1][y + 1].y),
               max(neighbourhood[x + 2][y + 0].y, neighbourhood[x + 2][y + 1].y)) *
           g_CMAA2_LocalContrastAdaptationAmount;
}

float ComputeLocalContrastH(int x, int y, in vec2 neighbourhood[4][4])
{
    // new, small kernel 4-connecting-edges-only local contrast adaptation
    return max(max(neighbourhood[x + 0][y + 1].x, neighbourhood[x + 1][y + 1].x),
               max(neighbourhood[x + 0][y + 2].x, neighbourhood[x + 1][y + 2].x)) *
           g_CMAA2_LocalContrastAdaptationAmount;
}

vec4 ComputeSimpleShapeBlendValues(vec4 edges, vec4 edgesLeft, vec4 edgesRight, vec4 edgesTop, vec4 edgesBottom,
                                   bool dontTestShapeValidity)
{
    // a 3x3 kernel for higher quality handling of L-based shapes (still rather basic and conservative)

    float fromRight = edges.r;
    float fromBelow = edges.g;
    float fromLeft = edges.b;
    float fromAbove = edges.a;

    float blurCoeff = g_CMAA2_SimpleShapeBlurinessAmount;

    float numberOfEdges = dot(edges, vec4(1, 1, 1, 1));

    float numberOfEdgesAllAround = dot(edgesLeft.bga + edgesRight.rga + edgesTop.rba + edgesBottom.rgb, vec3(1, 1, 1));

    // skip if already tested for before calling this function
    if (!dontTestShapeValidity) {
        // No blur for straight edge
        if (numberOfEdges == 1.0)
            blurCoeff = 0.0;

        // L-like step shape ( only blur if it's a corner, not if it's two parallel edges)
        if (numberOfEdges == 2.0)
            blurCoeff *= ((1.0 - fromBelow * fromAbove) * (1.0 - fromRight * fromLeft));
    }

    // L-like step shape
    if (numberOfEdges == 2.0) {
        blurCoeff *= 0.75;

        float k = 0.9;
        fromRight += k * (edges.g * edgesTop.r * (1.0 - edgesLeft.g) + edges.a * edgesBottom.r * (1.0 - edgesLeft.a));
        fromBelow += k * (edges.b * edgesRight.g * (1.0 - edgesTop.b) + edges.r * edgesLeft.g * (1.0 - edgesTop.r));
        fromLeft += k * (edges.a * edgesBottom.b * (1.0 - edgesRight.a) + edges.g * edgesTop.b * (1.0 - edgesRight.g));
        fromAbove += k * (edges.r * edgesLeft.a * (1.0 - edgesBottom.r) + edges.b * edgesRight.a * (1.0 - edgesBottom.b));
    }

    // Dampen the blurring effect when lots of neighbouring edges - additionally preserves text and texture detail
    blurCoeff *= clamp(1.30 - numberOfEdgesAllAround / 10.0, 0.0, 1.0);

    return vec4(fromLeft, fromAbove, fromRight, fromBelow) * blurCoeff;
}

/** @brief LoadEdge: the four edge bits of a pixel; 0 outside the picture, like a Load past a texture's size. */
uint LoadEdge(ivec2 pixelPos, ivec2 offset)
{
    ivec2 p = pixelPos + offset;
    if (p.x < 0 || p.y < 0 || p.x >= pc.size.x || p.y >= pc.size.y)
        return 0u;
    uint a = uint(p.x) % 2u;
    uint edge = edges_tex[uint(p.y) * edges_stride() + uint(p.x) / 2u];
    return (edge >> (a * 4u)) & 0xFu;
}
uint LoadEdge(uvec2 pixelPos, ivec2 offset) { return LoadEdge(ivec2(min(pixelPos, uvec2(65535u))), offset); }
