/**
 * @file pm4.h
 * @brief The PM4 command processor front end shared by the PS4 and PS5
 * profiles of the orbis guest: it walks a command buffer in guest memory,
 * keeps the register file the SET_*_REG packets write, follows indirect
 * buffers, and hands draws and dispatches to callbacks with that register
 * file. A profile (rl_orbis_pm4_profile) names the register ranges of its
 * GPU generation and the handler of every type-3 opcode; the shared
 * handlers here serve the packets every generation has, and a profile
 * overrides or adds its own (pm4_gfx7.c for the PS4, pm4_gfx10.c for the
 * PS5). Packet values follow AMD's PM4 definitions as Mesa's MIT-licensed
 * sid.h spells them (facts only).
 *
 * A packet the profile does not handle, a type 0 or type 1 packet, a
 * register write outside the profile's ranges, a read outside mapped guest
 * memory and indirect buffers nested past RL_ORBIS_PM4_IB_DEPTH fail the
 * walk with a message naming the packet's guest address;
 * rl_orbis_pm4_submit turns that into the "orbis-pm4" stop. Nothing is
 * skipped.
 */
#ifndef RELIFT_ORBIS_PM4_H
#define RELIFT_ORBIS_PM4_H

#include "core.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** @brief Type-3 opcodes the shared handlers serve. */
enum {
    RL_PM4_NOP = 0x10,
    RL_PM4_SET_BASE = 0x11,
    RL_PM4_DISPATCH_DIRECT = 0x15,
    RL_PM4_DISPATCH_INDIRECT = 0x16,
    RL_PM4_DRAW_INDEX_2 = 0x27,
    RL_PM4_DRAW_INDEX_AUTO = 0x2D,
    RL_PM4_DRAW_INDEX_OFFSET_2 = 0x35,
    RL_PM4_WRITE_DATA = 0x37,
    RL_PM4_INDIRECT_BUFFER = 0x3F,
    RL_PM4_SET_CONFIG_REG = 0x68,
    RL_PM4_SET_CONTEXT_REG = 0x69,
    RL_PM4_SET_SH_REG = 0x76,
    RL_PM4_SET_UCONFIG_REG = 0x79,
};

/** @brief The register spaces a SET_*_REG packet writes. */
typedef enum rl_orbis_pm4_space {
    RL_PM4_CONFIG,
    RL_PM4_SH,
    RL_PM4_CONTEXT,
    RL_PM4_UCONFIG,
    RL_PM4_SPACES,
} rl_orbis_pm4_space;

/** @brief How deep indirect buffers nest: the ring calls IB1, IB1 calls IB2. */
#define RL_ORBIS_PM4_IB_DEPTH 2u
/** @brief The most chained INDIRECT_BUFFER hops one submit follows. */
#define RL_ORBIS_PM4_CHAIN_HOPS (1u << 16)
/** @brief The most dwords one packet holds: the header and a 14-bit count plus one. */
#define RL_ORBIS_PM4_MAX_BODY 0x4000u
/** @brief Bases SET_BASE sets. */
#define RL_ORBIS_PM4_BASES 4u

/** @brief One register range in dwords: register byte offset / 4 from first, count registers. */
typedef struct rl_orbis_pm4_range {
    uint32_t first, count;
} rl_orbis_pm4_range;

/** @brief One type-3 packet as a handler sees it. */
typedef struct rl_orbis_pm4_packet {
    /** @brief Guest address of the header. */
    uint64_t addr;
    /** @brief The header, its opcode, its body length in dwords, and its predicate and shader-type bits. */
    uint32_t header, opcode, count;
    bool predicate, compute;
    /** @brief The body, count dwords; valid until the handler starts a nested walk (the buffer is shared). */
    const uint32_t *body;
} rl_orbis_pm4_packet;

/** @brief GFX10.3 VGT_PRIMITIVE_TYPE subset, in hardware order. */
typedef enum rl_orbis_primitive {
    RL_ORBIS_PRIM_NONE,
    RL_ORBIS_PRIM_POINTS,
    RL_ORBIS_PRIM_LINES,
    RL_ORBIS_PRIM_LINE_STRIP,
    RL_ORBIS_PRIM_TRIANGLES,
    RL_ORBIS_PRIM_TRIANGLE_FAN,
    RL_ORBIS_PRIM_TRIANGLE_STRIP,
    RL_ORBIS_PRIM_RECTANGLES,
} rl_orbis_primitive;

/** @brief Single GFX10 viewport and intersected, half-open scissor. */
typedef struct rl_orbis_raster {
    bool cull_front, cull_back, clockwise, dx_clip, viewport_enabled, w0_format, wireframe, discard, provoking_last;
    float x, y, width, height, min_depth, max_depth;
    float bias_constant, bias_slope;
    bool depth_clamp;
    uint32_t left, top, right, bottom;
} rl_orbis_raster;

/** @brief GFX10 attachment addresses are in bytes, pitch in bytes per row. */
typedef struct rl_orbis_attachment {
    uint64_t address;
    uint32_t width, height, pitch, bytes_per_pixel;
    uint32_t mode, pipe_bank_xor, storage_rows;
} rl_orbis_attachment;

/** @brief GFX10 BlendOp factors and CombFunc equation. */
typedef struct rl_orbis_equation {
    unsigned source, destination, operation;
} rl_orbis_equation;

static inline bool rl_orbis_shifted_mrt(uint32_t inputs, uint32_t format)
{
    return (inputs == 0x302 && (format == 0x44444 || format == 0x444444)) || (inputs == 0x402 && format == 0x14);
}

/** @brief Dense MRT contracts proven by the build-time export checker. */
static inline unsigned rl_orbis_color_count(uint32_t format)
{
    if (format == 0x74)
        return 2;
    unsigned count = 0;
    while ((format & 15) == 4 || (format & 15) == 1 || (format & 15) == 9) {
        count++;
        format >>= 4;
    }
    return !format && count ? count : 1;
}

typedef struct rl_orbis_color {
    rl_orbis_attachment image;
    unsigned write_mask, extra_layers;
    bool srgb, swap_rb, blend;
    enum { RL_ORBIS_RGBA8, RL_ORBIS_R32F, RL_ORBIS_RG32F, RL_ORBIS_RA32F, RL_ORBIS_RGBA16F, RL_ORBIS_RGBA16_UNORM,
           RL_ORBIS_RGBA16_UINT, RL_ORBIS_RGBA16_SINT, RL_ORBIS_RG16F, RL_ORBIS_RG16_UINT, RL_ORBIS_RGBA16_SNORM,
           RL_ORBIS_R8, RL_ORBIS_RG8, RL_ORBIS_A8, RL_ORBIS_RGBA32F,
           RL_ORBIS_R16F, RL_ORBIS_R16_UNORM, RL_ORBIS_R16_SNORM, RL_ORBIS_R16_UINT, RL_ORBIS_R16_SINT,
           RL_ORBIS_RG16_UNORM, RL_ORBIS_RG16_SNORM, RL_ORBIS_RG16_SINT, RL_ORBIS_PACKED } format;
    unsigned packed_index;
    rl_orbis_equation rgb, alpha;
    float constants[4];
    uint64_t dcc_base;
    uint32_t dcc_bytes;
} rl_orbis_color;

typedef struct rl_orbis_stencil_face {
    uint8_t compare, fail, pass, zfail, reference, mask, write_mask;
} rl_orbis_stencil_face;

typedef struct rl_orbis_depth {
    rl_orbis_stencil_face front, back;
    rl_orbis_attachment stencil;
    bool stencil_test, stencil_write;
    rl_orbis_attachment image;
    bool test, write, zrange_precision, bounds;
    float bounds_min, bounds_max;
    unsigned compare, extra_layers;
    rl_orbis_attachment htile;
    bool htile_zs, htile_tc;
} rl_orbis_depth;

/** @brief A draw as the callbacks see it. */
typedef struct rl_orbis_pm4_draw {
    /** @brief The packet's guest address and opcode. */
    uint64_t addr;
    uint32_t opcode;
    /** @brief Indices to draw; for DMA draws also the index buffer's guest address and its size in indices. */
    uint32_t count;
    uint64_t index_addr;
    uint32_t index_max;
    /** @brief VGT_DRAW_INITIATOR as the packet gives it. */
    uint32_t initiator;
    /** @brief GFX10 input assembly at this packet. Zero index stride means auto indices. */
    rl_orbis_primitive primitive;
    uint32_t instances, index_stride;
    bool restart;
    rl_orbis_raster raster;
    rl_orbis_color color[8];
    rl_orbis_depth depth;
} rl_orbis_pm4_draw;

/** @brief A compute dispatch as the callbacks see it. */
typedef struct rl_orbis_pm4_dispatch {
    uint64_t addr;
    uint32_t opcode;
    /** @brief Thread groups in x, y and z (read from guest memory for DISPATCH_INDIRECT). */
    uint32_t x, y, z;
    /** @brief COMPUTE_DISPATCH_INITIATOR as the packet gives it. */
    uint32_t initiator;
    /** @brief Original packet header for profile-specific dispatch checks. */
    uint32_t header;
} rl_orbis_pm4_dispatch;

typedef struct rl_orbis_pm4 rl_orbis_pm4;

/** @brief A type-3 handler: false after it set the walk's error (rl_orbis_pm4_fail). */
typedef bool rl_orbis_pm4_handler(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k);

/** @brief A GPU generation's packets and registers. */
typedef struct rl_orbis_pm4_profile {
    /** @brief Its name in reports (gfx7, gfx10.3). */
    const char *name;
    /** @brief The register range of each space; count 0 for a space the generation has no packet for. */
    rl_orbis_pm4_range ranges[RL_PM4_SPACES];
    /** @brief The handler of each type-3 opcode; NULL fails the walk naming the opcode. */
    rl_orbis_pm4_handler *handlers[256];
    /** @brief The name of a register by dword offset, NULL when unknown; optional (reports only). */
    const char *(*reg_name)(uint32_t reg);
    /** @brief Decode profile-specific state before passing a draw to its consumer. */
    bool (*prepare_draw)(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, rl_orbis_pm4_draw *d);
} rl_orbis_pm4_profile;

/** @brief PAL c5e80007 gfx9CmdUtil.cpp:233-268 and Mesa d31140da pkt3.json:63-90,254-293.
 * GFX10 release omits I$, K$ and GL1 range. Normalize its compact layout for validation. */
static inline const char *rl_orbis_gcr_error(uint32_t gcr, bool release, bool full)
{
    if (release) {
        if (gcr >> 12)
            return "reserved release bits";
        gcr = ((gcr & 3u) << 4) | ((gcr & 0xffcu) << 6);
    }
    unsigned gli = gcr & 3, gl1 = (gcr >> 2) & 3, gl2 = (gcr >> 11) & 3;
    if (gcr >> 19)
        return "reserved bits";
    if (gcr & (1u << 18))
        return "physical range";
    if (gcr & (1u << 13))
        return "discard";
    if (gcr & (1u << 10))
        return "GL2 US";
    if ((gcr >> 16) == 3)
        return "reserved sequence";
    if (gli == 3 || (gl1 && gl1 != 2) || (gl2 && gl2 != 2))
        return "unsupported range selector";
    if (full && (gli == 2 || (gl1 && (gcr & 0x200)) || (gl2 && (gcr & 0xc000))))
        return "missing finite range";
    return NULL;
}

/** @brief Where draws and dispatches go; the state passed is the register file at the packet. */
typedef struct rl_orbis_pm4_callbacks {
    void *user;
    uint32_t (*flip)(uint32_t index, uint64_t marker);
    const char *(*wait_buffer)(uint32_t index);
    bool (*acquire_range)(uint64_t addr, uint64_t bytes);
    bool (*draw)(void *user, rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const rl_orbis_pm4_draw *d);
    bool (*dispatch)(void *user, rl_orbis_pm4 *p, const rl_orbis_pm4_packet *packet, const rl_orbis_pm4_dispatch *d);
    /** @brief The GPU clock counter an end-of-pipe timestamp writes; NULL when the runtime has none. */
    uint64_t (*timestamp)(void *user);
    uint64_t (*realtime)(void *user);
    /** @brief An end-of-pipe interrupt with the address and value the packet wrote; NULL when the runtime takes none. */
    bool (*interrupt)(void *user, const rl_orbis_pm4 *p, uint64_t addr, uint64_t value);
    bool (*agc_eop_event)(void);
} rl_orbis_pm4_callbacks;

/** @brief One command processor: the profile, its register file and the walk's state. */
struct rl_orbis_pm4 {
    const rl_orbis_pm4_profile *profile;
    rl_orbis_pm4_callbacks cb;
    const struct rl_orbis_graphics_index *graphics_index;
    struct {
        bool enabled, warned;
        unsigned count, next;
        rl_orbis_attachment colors[32];
        uint64_t label, value, mask;
    } wait_check;
    /** @brief Reads guest memory, false when any byte is not mapped (rl_orbis_read by default). */
    bool (*read)(uint64_t addr, void *dst, size_t n);
    /** @brief Writes guest memory, false when any byte is not mapped (rl_orbis_write by default). */
    bool (*write)(uint64_t addr, const void *src, size_t n);
    const char *(*publish)(uint64_t addr, const uint8_t *before, const uint8_t *after, size_t n, bool locked);
    /** @brief The register file, one array per space, profile->ranges[s].count words each. */
    uint32_t *regs[RL_PM4_SPACES];
    uint8_t *written[RL_PM4_SPACES];
    /** @brief The guest addresses SET_BASE set. */
    uint64_t base[RL_ORBIS_PM4_BASES];
    /** @brief GFX10 auto-index draws require a new index type before the next DMA draw. */
    bool index_type_invalid;
    /** @brief GFX10 DMA binding, independent of SET_BASE and in units of indices. */
    uint64_t index_base;
    uint32_t index_size;
    bool have_index_base, have_index_size;
    /** @brief The indirect buffer depth of the walk and the chain hops of the submit. */
    unsigned depth, hops;
    uint64_t *ib_path;
    unsigned ib_used, ib_capacity;
    bool acb, worker, shadow_draw;
    /** @brief Packets the walk handled. */
    uint64_t packets;
    /** @brief The first failed packet, including independent GFX10 draw issues. */
    char error[16384];
    char detail[16384];
    /** @brief One packet body. */
    uint32_t body[RL_ORBIS_PM4_MAX_BODY];
    void (*diagnose_draw)(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const rl_orbis_pm4_draw *d);
    /** @brief Serialized walker with synchronous guest writeback between packets.
     * Draw snapshots require every preceding writer to finish before advancing.
     * DMA_DATA is synchronous; any deferred writer must clear this guarantee. */
    bool ordered_memory;
    bool predicate_set, predicate_pass;
    /** @brief Nonempty command span for a synchronous, single-owner MEC stream. */
    uint64_t mec_begin, mec_end;
    void (*observe)(const rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k);
    void (*observe_done)(bool complete);
    uint64_t *launch_writers;
    /** @brief Queue-local authored provenance. Never restored with register values. */
    struct {
        uint64_t epoch;
        unsigned setters;
        bool guarded, sealed;
        struct { uint64_t command, source, generation; bool direct; } word[2];
    } fast_writer;
    /** @brief Only completed draw resources, owned by this command stream. */
    bool published_color, trace_samples, versioned_input;
    /** @brief Test-only counter and opt-in. Requires an isolated VM with no
     * external borrowers, imports, instrumentation or untracked writers. */
    unsigned *isolated_input_skips;
    unsigned sample_hits, sample_misses;
    struct rl_orbis_draw_spare *draw_spare;
    void (*free_spare)(struct rl_orbis_draw_spare *);
    struct rl_draw_capture *isolated_draw;
};

/** @brief The PS4 (Liverpool, gfx7) and PS5 (gfx10.3) profiles. */
unsigned rl_orbis_gfx10_release_index(unsigned event, unsigned gcr, unsigned sel);
bool rl_orbis_pm4_release_label(rl_orbis_pm4 *p, uint64_t addr, const void *src, size_t bytes);
bool rl_orbis_gfx10_simple_event(uint64_t type);
unsigned rl_orbis_gfx10_event_index(uint64_t type);
extern const rl_orbis_pm4_profile rl_orbis_pm4_gfx7, rl_orbis_pm4_gfx10;

void rl_orbis_agc_initial_context(rl_orbis_pm4 *p);

/** @brief Resolve GFX10 fill and polygon offset for both catalog selection and draw setup. */
uint32_t rl_orbis_gfx10_polygon_mode(const rl_orbis_pm4 *p, rl_orbis_primitive primitive);
const char *rl_orbis_gfx10_polygon(const rl_orbis_pm4 *p, uint32_t mode, rl_orbis_raster *r);

/** @brief Project a statically proven VS route onto a single Vulkan draw. */
bool rl_orbis_gfx10_route(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, rl_orbis_pm4_draw *d, unsigned layer, unsigned vp);

/** @brief A command processor for profile, with its register file zeroed; NULL when out of memory. */
rl_orbis_pm4 *rl_orbis_pm4_new(const rl_orbis_pm4_profile *profile, rl_orbis_pm4_callbacks cb);
/** @brief Binds a checked command span to one fresh compute register file. */
rl_orbis_pm4 *rl_orbis_pm4_map_mec(rl_orbis_pm4_callbacks cb, uint64_t addr, uint64_t bytes);
/** @brief Frees it. */
void rl_orbis_pm4_free(rl_orbis_pm4 *p);
/** @brief Isolated submit only: under g_submit and before the VM lock,
 * exclude new PM4 walks without waiting for active walks to retire. NULL
 * changed starts a new attempt, otherwise report any intervening walk.
 * On success pair with idle_unlock after dropping the VM lock. */
const char *rl_orbis_pm4_idle_lock(bool *changed);
void rl_orbis_pm4_idle_unlock(void);
/** @brief Walks dwords command words at addr; false with p->error set on the first failure. */
bool rl_orbis_pm4_run(rl_orbis_pm4 *p, uint64_t addr, uint64_t dwords);
/** @brief Walks a submitted buffer, stopping the process with the "orbis-pm4" report on failure. */
void rl_orbis_pm4_submit(rl_orbis_pm4 *p, uint64_t addr, uint64_t dwords);
/** @brief Records the walk's failure at the packet k and gives false. */
bool rl_orbis_pm4_fail(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const char *fmt, ...) RL_PRINTF(3, 4);
void rl_orbis_pm4_detail(rl_orbis_pm4 *p, const char *fmt, ...) RL_PRINTF(2, 3);

/** @brief The register at dword offset reg (byte offset / 4) in any space, 0 outside the profile's ranges. */
uint32_t rl_orbis_pm4_reg(const rl_orbis_pm4 *p, uint32_t reg);
/** @brief Writes n registers from reg in space s; false outside the space's range. */
bool rl_orbis_pm4_set(rl_orbis_pm4 *p, rl_orbis_pm4_space s, uint32_t reg, const uint32_t *v, uint32_t n);

/** @brief Synchronous memory destinations of WRITE_DATA after profile-specific control validation. */
bool rl_orbis_pm4_write_data(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, uint32_t allowed);

/** @brief Prepare and submit one decoded draw through the profile and callbacks. */
bool rl_orbis_pm4_emit_draw(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, rl_orbis_pm4_draw *d);

/** @brief The shared handlers a profile lists. */
rl_orbis_pm4_handler rl_orbis_pm4_nop, rl_orbis_pm4_set_base, rl_orbis_pm4_set_config_reg, rl_orbis_pm4_set_sh_reg,
    rl_orbis_pm4_set_context_reg, rl_orbis_pm4_set_uconfig_reg, rl_orbis_pm4_indirect_buffer, rl_orbis_pm4_draw_index_auto,
    rl_orbis_pm4_draw_index_2, rl_orbis_pm4_dispatch_direct, rl_orbis_pm4_dispatch_indirect;

#endif
