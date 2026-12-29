/**
 * @file rlpc.h
 * @brief The Nintendo 3DS GPU's command processor (gpus/pica's cmd module) behind a C ABI: the runtime hands it each
 * command list gsp::Gpu's ProcessCommandList submits; it walks the list, keeps the register state and the vertex
 * shader unit's memories, and for each draw hands the sink what a Vulkan host needs: the vertex shader and the
 * fragment stage as SPIR-V (keyed, so a pipeline is built once per key), the vertices fetched and expanded to a
 * triangle list, the uniforms, the fragment data, the textures decoded to RGBA8, the output merger as Vulkan state
 * and the render targets. Nothing of the guest's GPU programs runs on the CPU: the vertex program is translated.
 *
 * All events reach the sink on the thread that called rlpc_run, in list order. Every pointer in a call to the sink is
 * valid only during that call.
 */
#ifndef RELIFT_RLPC_H
#define RELIFT_RLPC_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @brief The ABI version this header describes; rlpc_abi() must equal it. */
#define RLPC_ABI 11

/** @brief Floats a set-up vertex takes: the shader inputs v0..v15, four components each, at vertex locations 0..15. */
#define RLPC_VERTEX_FLOATS 64

/** @brief Descriptor bindings of set 0: the fragment data (uniform block), textures 0-2 (combined image samplers),
 * the lighting tables (storage block) and the vertex uniforms (uniform block). */
#define RLPC_BIND_FRAG 0
#define RLPC_BIND_TEX 1
#define RLPC_BIND_BORDER 10
#define RLPC_BIND_LUT 5
#define RLPC_BIND_VERT 6
/** @brief The geometry stage's compute passes (rlpc_geometry), storage blocks of set 0: the pass's input (the
 * vertices for the vertex pass, its records for the geometry pass), its output (records, or the triangles the
 * geometry shader emitted, which the draw then reads as its vertex buffer) and the geometry pass's input table. */
#define RLPC_BIND_GS_IN 7
#define RLPC_BIND_GS_OUT 8
#define RLPC_BIND_GS_GATHER 9
/** @brief Words of a vertex record: the output registers o0..o15, four components each. */
#define RLPC_RECORD_WORDS 64
/** @brief A compute pass's invocation i runs as workgroup (i % RLPC_DISPATCH_ROW, i / RLPC_DISPATCH_ROW); each
 * workgroup is one invocation. */
#define RLPC_DISPATCH_ROW 65535u
/** @brief Gather table word 1 (rlpc_geometry): a counting pass, which writes no triangle and leaves each
 * invocation's primitive count at its place word; then a placing pass, which writes each invocation's triangles
 * from its place on, those under the limit. */
#define RLPC_GS_COUNT_PASS 0xFFFFFFFFu
#define RLPC_GS_PLACED_PASS 0xFFFFFFFEu
/** @brief Count results in place of a primitive count when the invocation did not reach END. */
#define RLPC_GS_ABORTED 0xFFFFFFFFu
#define RLPC_GS_STEP_LIMIT 0xFFFFFFFEu

/** @brief The command processor; opaque. */
typedef struct rlpc rlpc;

/** @brief A texture unit's image and sampler. */
typedef struct rlpc_texture {
    /** @brief 1 when the draw samples the unit; the rest of the struct is then valid. */
    uint32_t used;
    /** @brief Identifies the decoded texels (hash of address, format, size, levels and bytes). */
    uint64_t id;
    uint32_t width, height, levels;
    /** @brief 1 for a 2D texture, 6 for a cube (faces +X, -X, +Y, -Y, +Z, -Z: Vulkan's layer order). */
    uint32_t faces;
    /** @brief The faces back to back, each face's levels back to back, each level's RGBA8 texels row by row, row 0
     * the one t = 0 samples. */
    const uint8_t *rgba;
    /** @brief Wrap per axis: 0 clamp to edge, 1 clamp to border, 2 repeat, 3 mirrored repeat. */
    uint8_t wrap_s, wrap_t, mag_linear, min_linear, mip_linear;
    uint8_t border[4];
    uint8_t min_level;
    /** @brief Signed mip bias in 1/256 levels. */
    int16_t lod_bias;
} rlpc_texture;

/** @brief The output merger as Vulkan state (VkBlendFactor, VkBlendOp, VkCompareOp, VkStencilOp and VkLogicOp
 * numbers). Front and back stencil faces alike. */
typedef struct rlpc_vk {
    uint32_t blend_enable, src_color, dst_color, color_op, src_alpha, dst_alpha, alpha_op;
    /** @brief VkColorComponentFlags. */
    uint32_t write_mask;
    uint32_t logic_op_enable, logic_op;
    float blend_constants[4];
    uint32_t depth_test, depth_write, depth_compare;
    uint32_t stencil_test, stencil_fail, stencil_pass, stencil_depth_fail, stencil_compare;
    uint32_t stencil_compare_mask, stencil_write_mask, stencil_reference;
} rlpc_vk;

/** @brief Colour formats (GPUREG_COLORBUFFER_FORMAT bits 16-18) and depth formats (GPUREG_DEPTHBUFFER_FORMAT). */
enum { RLPC_RGBA8 = 0, RLPC_RGB8 = 1, RLPC_RGBA5551 = 2, RLPC_RGB565 = 3, RLPC_RGBA4 = 4 };
enum { RLPC_D16 = 0, RLPC_D24 = 2, RLPC_D24S8 = 3 };

/** @brief Where a draw renders: physical addresses (0: none), size in pixels, formats. */
typedef struct rlpc_target {
    uint32_t color, depth, width, height, color_format, depth_format, block32;
} rlpc_target;

/** @brief A draw's geometry stage, as compute passes before it.
 *
 * Pass 1 runs vs once per vertex of rlpc_draw.vertices (vertex_count of them; RLPC_BIND_GS_IN) and writes one
 * record of RLPC_RECORD_WORDS words per vertex (RLPC_BIND_GS_OUT). Pass 2 runs gs for `invocations` (N)
 * invocations with those records at RLPC_BIND_GS_IN, the gather table at RLPC_BIND_GS_GATHER (writable) and
 * `uniforms` at RLPC_BIND_VERT. Gather word 1 is the pass, word 2 + N + i invocation i's place and word 2 + 2N the
 * limit L. A placing pass (RLPC_GS_PLACED_PASS) writes invocation i's t-th triangle, as 3 vertices of
 * RLPC_RECORD_WORDS words, at triangle place + t (wrapping) of RLPC_BIND_GS_OUT when that is under L; the buffer
 * must start zeroed (places no primitive filled then have no area). With capacity > 0 (every invocation emits at
 * most that many) the table comes placed: invocation i from i * capacity, L = N * capacity. With capacity 0 it
 * comes as RLPC_GS_COUNT_PASS: run it once (it writes each invocation's count at its place word), make each place
 * the sum of the counts before it and L the total, set RLPC_GS_PLACED_PASS and run pass 2 again. When L triangles
 * do not fit, run the placing pass and the draw once per window of triangles [s, s + W): places less s, L = the
 * window's size. The draw binds the triangles as its vertex buffer (RLPC_VERTEX_FLOATS floats a vertex) and
 * draws all L * 3 of them with rlpc_draw.vs. */
typedef struct rlpc_geometry {
    uint64_t vs_key, gs_key;
    const uint32_t *vs;
    size_t vs_words;
    const uint32_t *gs;
    size_t gs_words;
    const uint32_t *uniforms;
    uint32_t uniform_words;
    const uint32_t *gather;
    uint32_t gather_words;
    uint32_t invocations, capacity;
} rlpc_geometry;

/** @brief One draw. */
typedef struct rlpc_draw {
    /** @brief Keys of the programs: equal keys, byte-equal SPIR-V. Entry points are named "main". */
    uint64_t vs_key, fs_key;
    const uint32_t *vs;
    size_t vs_words;
    const uint32_t *fs;
    size_t fs_words;
    /** @brief A triangle list, RLPC_VERTEX_FLOATS floats a vertex; with a geometry stage, the vertices its vertex
     * pass shades. */
    const float *vertices;
    uint32_t vertex_count;
    /** @brief The vertex uniforms (binding RLPC_BIND_VERT), the fragment data (RLPC_BIND_FRAG) and the lighting
     * tables (RLPC_BIND_LUT), in words. */
    const uint32_t *vert_uniforms;
    uint32_t vert_uniform_words;
    const uint32_t *frag_data;
    uint32_t frag_data_words;
    const uint32_t *luts;
    uint32_t lut_words;
    rlpc_texture tex[3];
    rlpc_vk vk;
    /** @brief The viewport in render-target pixels (x, y, width, height); depth range 0..1. */
    float viewport[4];
    /** @brief Scissor box, inclusive-exclusive x0 y0 x1 y1. */
    uint32_t scissor[4];
    /** @brief 0 no culling, 1 cull counter-clockwise, 2 cull clockwise (GPUREG_FACECULLING_CONFIG). */
    uint32_t cull;
    rlpc_target target;
    /** @brief The geometry stage, or NULL. */
    const rlpc_geometry *geometry;
} rlpc_draw;

/** @brief Guest memory: a pointer to len bytes at physical address addr, or NULL when not all are mapped. */
typedef const uint8_t *(*rlpc_read_fn)(void *user, uint32_t addr, uint32_t len);

/** @brief The sink. Any member may be NULL. */
typedef struct rlpc_sink {
    void *user;
    void (*draw)(void *user, const rlpc_draw *d);
    /** @brief GPUREG_FRAMEBUFFER_FLUSH. */
    void (*flush)(void *user);
    /** @brief A draw that was not made, and why (the processor goes on with the list). */
    void (*stop)(void *user, const char *why);
    void (*unmodeled_writes)(void *user, const char *summary);
    bool (*irq_request)(void *user, uint16_t word, uint32_t value, uint32_t mask);
} rlpc_sink;

/** @brief The library's ABI version (RLPC_ABI). */
uint32_t rlpc_abi(void);
/** @brief A new processor at the GPU's power-on state. NULL on failure. */
rlpc *rlpc_new(rlpc_read_fn read, void *read_user, const rlpc_sink *sink);
void rlpc_free(rlpc *g);
/** @brief Runs a command list of n words. */
void rlpc_run(rlpc *g, const uint32_t *words, size_t n);
/** @brief Draws made so far. */
uint64_t rlpc_draws(const rlpc *g);

/** @brief An 8x8-tiled colour buffer of format fmt, w by h pixels, to RGBA8 rows (row 0 the buffer's first row).
 * Returns 0, or -1 for an unknown format or a size that is not a multiple of 8. */
int rlpc_color_to_rgba(uint32_t fmt, uint32_t w, uint32_t h, const uint8_t *src, uint8_t *rgba);
/** @brief The reverse of rlpc_color_to_rgba. */
int rlpc_rgba_to_color(uint32_t fmt, uint32_t w, uint32_t h, const uint8_t *rgba, uint8_t *dst);
/** @brief An 8x8-tiled depth buffer to depth in 0..1 and stencil per pixel (stencil may be NULL). */
int rlpc_depth_to_float(uint32_t fmt, uint32_t w, uint32_t h, const uint8_t *src, float *depth, uint8_t *stencil);
/** @brief The reverse of rlpc_depth_to_float (stencil NULL writes zero stencil). */
int rlpc_float_to_depth(uint32_t fmt, uint32_t w, uint32_t h, const float *depth, const uint8_t *stencil,
                        uint8_t *dst);
/** @brief Bytes a pixel of colour format fmt (depth format with is_depth) takes, 0 for an unknown one. */
uint32_t rlpc_format_bytes(uint32_t fmt, uint32_t is_depth);

/** @brief The VkFormats a host may keep colour format fmt (depth format with is_depth) in, best first: the packed
 * format of the same channel widths and its other channel orders, then R8G8B8A8 (RGBA8 and RGB8 have only that; RGB8
 * renders with alpha writes masked); D16 then X8_D24 and D32; D24 then D32, D24S8 and D32S8; D24S8 then D32S8. Writes
 * up to max of them to out (out may be NULL) and returns how many there are, 0 for an unknown format. */
uint32_t rlpc_host_formats(uint32_t fmt, uint32_t is_depth, uint32_t *out, uint32_t max);
/** @brief Bytes a pixel of a VkFormat from rlpc_host_formats takes in a buffer copy (the depth aspect of a depth
 * format; its stencil aspect is one byte), 0 for another format. */
uint32_t rlpc_host_bytes(uint32_t vk_format);
/** @brief An 8x8-tiled colour buffer of format fmt to w by h pixels of vk_format (row 0 the window's bottom row, the
 * buffer's last): a pixel keeps its bits when vk_format has its channel widths. 0, or -1 as rlpc_color_to_rgba. */
int rlpc_color_to_host(uint32_t fmt, uint32_t vk_format, uint32_t w, uint32_t h, uint32_t block32,
                       const uint8_t *src, uint8_t *dst);
/** @brief The reverse of rlpc_color_to_host (a wider vk_format is truncated to fmt's widths). */
int rlpc_host_to_color(uint32_t fmt, uint32_t vk_format, uint32_t w, uint32_t h, uint32_t block32,
                       const uint8_t *src, uint8_t *dst);
/** @brief An 8x8-tiled depth buffer to the depth aspect of vk_format (same width: the value; wider integer: scaled;
 * D32: value / max) and one stencil byte a pixel (stencil may be NULL). */
int rlpc_depth_to_host(uint32_t fmt, uint32_t vk_format, uint32_t w, uint32_t h, uint32_t block32,
                       const uint8_t *src, uint8_t *depth,
                       uint8_t *stencil);
/** @brief The reverse of rlpc_depth_to_host (stencil NULL writes zero stencil). */
int rlpc_host_to_depth(uint32_t fmt, uint32_t vk_format, uint32_t w, uint32_t h, uint32_t block32,
                       const uint8_t *depth, const uint8_t *stencil, uint8_t *dst);

#ifdef __cplusplus
}
#endif

#endif
