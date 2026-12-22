/**
 * @file rlfl.h
 * @brief The GameCube/Wii GPU front end (gpus/flipper) behind a C ABI: the runtime feeds it the bytes the CPU writes
 * to the gather pipe; it decodes them, keeps the CP/XF/BP state, and for each draw hands the sink everything a
 * host renderer needs: the vertex and fragment programs as SPIR-V (keyed, so a pipeline is built once per key), the
 * vertices unpacked to floats, the register buffer and the decoded textures.
 *
 * All events reach the sink on the thread that called rlfl_write, in stream order. Every pointer in a call
 * to the sink is valid only during that call. A sink may synchronously write MEM1 (but not the rlfl_write input
 * bytes); the next command, even within a display list, sees those writes. No concurrent MEM1 writes are allowed.
 */
#ifndef RELIFT_RLFL_H
#define RELIFT_RLFL_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @brief The ABI version this header describes; rlfl_abi() must equal it. */
#define RLFL_ABI 4

/** @brief Floats a vertex takes (relift_gpu_flipper::shader::VERTEX_FLOATS). */
#define RLFL_VERTEX_FLOATS 32
/** @brief Texture maps a draw can sample. */
#define RLFL_MAPS 8

/** @brief The GPU front end; opaque. */
typedef struct rlfl rlfl;

/** @brief What the vertices make (after the front end expanded quads, strips and fans to triangle lists). */
typedef enum rlfl_prim { RLFL_TRIANGLES = 0, RLFL_LINES = 1, RLFL_POINTS = 2 } rlfl_prim;

/** @brief A texture map's decoded image and sampler. */
typedef struct rlfl_map {
    /** @brief 1 when the map is used by this draw's programs; the rest of the struct is then valid. */
    uint32_t used;
    /** @brief Identifies the decoded contents (hash of address, format, size, palette and bytes): equal ids, equal pixels. */
    uint64_t id;
    uint32_t width, height;
    /** @brief The levels' RGBA8 texels back to back, each level row-major, top row first. */
    const uint8_t *rgba;
    /** @brief Wrap per axis: 0 clamp, 1 repeat, 2 mirror (BP 0x80 + map). */
    uint8_t wrap_s, wrap_t;
    /** @brief 1 for linear magnification; min filter 0 nearest, 1 linear (the programs filter by hand from the registers). */
    uint8_t mag_linear, min_linear;
    /** @brief Mip levels in rgba, level 0 first, each (width >> n, height >> n, at least 1) texels (0 reads as 1). */
    uint8_t levels;
} rlfl_map;

/** @brief One draw. */
typedef struct rlfl_draw {
    /** @brief The key of the programs: equal keys, byte-equal SPIR-V. A host caches pipelines by it. */
    uint64_t key;
    /** @brief The vertex program, SPIR-V words; the fragment program. Entry points are named "main". */
    const uint32_t *vert;
    size_t vert_words;
    const uint32_t *frag;
    size_t frag_words;
    rlfl_prim prim;
    /** @brief Set-up vertices (three a triangle, always triangles), RLFL_VERTEX_FLOATS floats each, laid out per
     * relift_gpu_flipper::shader::LOC_OFFSETS: the position is x / 2048 and -y / 2048 for EFB pixels x, y. */
    const float *vertices;
    uint32_t vertex_count;
    /** @brief The register buffer (set 0, binding 0, a read-only storage buffer): 0x1208 words,
     * then one record of planes per triangle. XF memory words at 0,
     * XF registers at 0x1000, BP register n at 0x1100 + n, TEV konst registers at 0x1200. */
    const uint32_t *regs;
    uint32_t regs_words;
    /** @brief Map n is binding 1 + n of set 0 (a combined image sampler). */
    rlfl_map maps[RLFL_MAPS];
    /** @brief The viewport the set-up vertices are drawn with, always -2048 -2048 4096 4096 (the guest's XF viewport is
     * applied by the front end), and its depth range, 0..1. */
    float vp_x, vp_y, vp_w, vp_h, vp_near, vp_far;
    /** @brief Scissor box in EFB pixels, inclusive-exclusive: x0 y0 x1 y1. */
    uint32_t scissor[4];
} rlfl_draw;

/** @brief Optional v1 exact-view contract. This does not change RLFL_ABI or the legacy sink. */
#define RLFL_TEXTURE_VIEWS_V1 1u
#define RLFL_MAP_CPU_RGBA 1u
#define RLFL_MAP_RESIDENT_IMAGE 2u
#define RLFL_DRAW_OK 0
#define RLFL_DRAW_NEED_CPU 1

typedef struct rlfl_view_key_v1 {
    uint64_t binding_epoch, generation;
    /** @brief Canonical physical MEM1 address, complete byte span and tight tile-row stride, in bytes. */
    uint32_t address, byte_len, width, height, stride, format;
} rlfl_view_key_v1;

typedef struct rlfl_map_v1 {
    /** @brief Unused (0), CPU_RGBA (nonnull rgba, CPU-content id, zero token), or RESIDENT_IMAGE (nonzero
     * token, NULL rgba, zero id). */
    uint32_t kind;
    uint64_t id, token;
    uint32_t width, height;
    const uint8_t *rgba;
    uint8_t wrap_s, wrap_t, mag_linear, min_linear, levels;
} rlfl_map_v1;

/** @brief Geometry, programs, registers and sampler fields have the same meaning as in rlfl_draw. */
typedef struct rlfl_draw_v1 {
    uint64_t binding_epoch, key;
    const uint32_t *vert;
    size_t vert_words;
    const uint32_t *frag;
    size_t frag_words;
    int prim;
    const float *vertices;
    uint32_t vertex_count;
    const uint32_t *regs;
    uint32_t regs_words;
    rlfl_map_v1 maps[RLFL_MAPS];
    float viewport[6];
    uint32_t scissor[4];
} rlfl_draw_v1;

typedef struct rlfl_texture_views_v1 {
    uint32_t version, size;
    void *user;
    /** @brief Return 0 for CPU fallback or a token borrowed through the corresponding draw attempt.
     * Do not write RAM, allocate backing, evict, or invalidate previously issued tokens during a query. */
    uint64_t (*query)(void *user, const rlfl_view_key_v1 *key);
    /** @brief Preflight all tokens before recording. OK owns the draw; NEED_CPU records nothing and is only
     * valid with a resident map. The one retry has fresh CPU texels and the same prepared geometry. All other
     * statuses are errors. A recorded draw must retain its resources separately through GPU retirement. */
    int (*draw)(void *user, const rlfl_draw_v1 *d);
} rlfl_texture_views_v1;

/** @brief Optional export. Consumers built without a provider must not reference this symbol: an older ABI4
 * archive may lack it. Copies a config with version 1, size sizeof(rlfl_texture_views_v1) and both callbacks,
 * or disables the extension with NULL. Returns -1 without changing a binding on error. Call outside rlfl_write.
 * The callbacks/user must stay valid until replaced, disabled or freed. Keys and tokens belong to one front end
 * and renderer pair; providers sharing user data must partition identities. Callbacks must not reenter the front
 * end or change its bindings. The compact empty sink takes precedence; all other draws go only to the typed sink
 * when enabled. Residency requires a write-stamp tracker; a generation of 0 can be valid. */
int rlfl_set_texture_views_v1(rlfl *g, const rlfl_texture_views_v1 *config);
/** Current provider epoch, zero if disabled or exhausted. Outside rlfl_write only. */
uint64_t rlfl_view_epoch_v1(const rlfl *g);

/** @brief Optional optimization for a provider which knows exactly what it landed.
 * Immediately after NEED_CPU, certify ALL writes by that attempt (including unrelated
 * pending copies) by setting *address to a physical MEM1 start and returning a covering
 * byte count. Return zero for unknown coverage or ANY MEM2 write. Missing or invalid
 * reports invalidate all RAM texture slots. Never modify RAM, reenter or retain address.
 * Uses the provider's user and lifetime. Set outside rlfl_write after installing views;
 * NULL clears it, as does any successful views replacement. Returns -1 without a live
 * front end and installed provider, 0 otherwise. Older ABI4 archives may lack this export. */
typedef uint32_t (*rlfl_retry_landing_v1)(void *user, uint32_t *address);
int rlfl_set_retry_landing_v1(rlfl *g, rlfl_retry_landing_v1 callback);

/** @brief An EFB copy (BP 0x52): to the XFB in main memory, or to a texture. */
typedef struct rlfl_copy {
    /** @brief Destination physical address (BP 0x4B..0x4D shifted back). */
    uint32_t dest;
    /** @brief 1 when the copy goes to a texture, 0 when to the XFB. */
    uint32_t to_texture;
    /** @brief Source rectangle in the EFB: x, y, w, h. */
    uint32_t src[4];
    /** @brief 1 when the copy clears the EFB afterwards (color, alpha, z each); the clear color is the BP 0x4F word. */
    uint32_t clear_color, clear_alpha, clear_z;
    uint32_t clear_rgba;
    uint32_t clear_zvalue;
    /** @brief The frame count: copies to the XFB so far, this one included. */
    uint64_t frame;
    /** @brief The EFB's pixel format (BP 0x43 bits 0-2): 1 RGBA6_Z24 packs colour words six bits a channel, A lowest;
     *  2 RGB565_Z16 uses the low 16 bits of each word; otherwise R8G8B8, R highest, no alpha. */
    uint32_t pixel_format;
    /** @brief Byte pitch, resolved GX target format, Z source, intensity conversion, 2x2 reduction. */
    uint32_t stride, format, depth, intensity, half_scale;
    /** @brief Weights for adjacent rows in 64ths; top/bottom clamp bits; gamma selector. */
    uint32_t filter[3], clamp, gamma;
    /** @brief Raw 8.8 Y scale, reciprocal flag and frame-to-field selector. */
    uint32_t y_scale, invert, field;
    /** @brief BP 0x43 (depth compression) and BP 0x00 (multisampling) at the copy trigger. */
    uint32_t pe_control, gen_mode;
} rlfl_copy;

/** @brief How the fragment programs reach the EFB, which they blend themselves (rlfl_set_pe). Each mode uses two
 *  R32_UINT images, colour then depth, at descriptor bindings 9 and 10. Binding 11 is a writable PE feedback
 *  storage buffer of 16 uint32_t words, starting with the four inclusive bounds. */
typedef enum rlfl_pe {
    /** @brief Colour attachments 0 and 1, read as input attachments 0 and 1 in rasterization order. */
    RLFL_PE_FETCH = 1,
    /** @brief Storage images in a fragment shader pixel interlock (ordered). */
    RLFL_PE_INTERLOCK = 2,
    /** @brief Storage images; the host separates primitives that may share a pixel with barriers. */
    RLFL_PE_ORDERED = 3,
    /** @brief As above, running the pixel engine once per covered sample. Sample s is at x + 640*s in each image.
     * Fragment specialization constants 0 and 1 give the x and y locations in sixteenths, four bits per sample. */
    RLFL_PE_COVERED_INTERLOCK = 4,
    RLFL_PE_COVERED_ORDERED = 5,
} rlfl_pe;

/** @brief The sink: what the host does for each event. Any member may be NULL. */
typedef struct rlfl_sink {
    void *user;
    void (*draw)(void *user, const rlfl_draw *d);
    void (*copy)(void *user, const rlfl_copy *c);
    /** @brief PE_DONE (BP 0x45, low byte 2). */
    void (*finish)(void *user);
    /** @brief PE_TOKEN: latch the value on every write. interrupt is 0 for BP 0x47 and 1 for BP 0x48. */
    void (*token)(void *user, uint16_t value, uint32_t interrupt);
    /** @brief BP 55/56 bounding box seeds and BP 57 metric resets in stream order, after the BP mask. */
    void (*feedback)(void *user, uint32_t reg, uint32_t value);
} rlfl_sink;

/** @brief Chooses the EFB access of the fragment programs made from now on (rlfl_pe); 0, or -1 for an unknown one. */
int rlfl_set_pe(rlfl *g, uint32_t mode);

/** @brief Deliver draws with no output vertices to empty instead of draw, without preparing maps or registers.
 * Pass NULL to restore full draws. The callback receives the sink user; returns 0 or -1 for a NULL front end. */
int rlfl_set_empty_sink(rlfl *g, void (*empty)(void *user, uint32_t gen_mode, uint32_t pe_control));

/** @brief Gives a Wii front end its MEM2 (physical 0x10000000 up), where Wii games keep display lists, arrays,
 * palettes and textures, and switches on Hollywood's wider palette fetch. 0, or -1 for a NULL front end or a NULL
 * mem2 with a length. Call outside rlfl_write. The bank stays readable until replaced, detached (NULL, 0),
 * or the front end is freed. */
int rlfl_set_mem2(rlfl *g, const uint8_t *mem2, size_t mem2_len);

/** @brief Gives the front end the host's write stamps of physical main memory [addr, addr + len): a value that changes
 *  whenever a byte of it is written (rl_wstamp_arm, which also starts watching it). A texture drawn again with the same
 *  registers and stamp is not read again. stamp NULL: none (each draw compares the bytes). 0, or -1 for NULL g. */
int rlfl_set_stamps(rlfl *g, uint64_t (*stamp)(void *user, uint32_t addr, uint32_t len), void *user);

/** @brief The library's ABI version (RLFL_ABI). */
uint32_t rlfl_abi(void);

/** @brief A new front end over `mem1` (RL_GC_MEM1_SIZE bytes of guest-byte-order main memory, read for
 * indexed arrays, display lists, vertex arrays and textures; the caller keeps it alive). NULL on failure. */
rlfl *rlfl_new(const uint8_t *mem1, size_t mem1_len, const rlfl_sink *sink);
void rlfl_free(rlfl *g);

/** @brief Feeds bytes of the command stream (any length; a command may span calls). Returns 0, or -1 with the
 * message in rlfl_error(g) after a stream error (the front end stays usable and resynchronizes at the next call). */
int rlfl_write(rlfl *g, const uint8_t *bytes, size_t n);
/** @brief Current BP PE_CONTROL (0x43), for CPU EFB accesses between commands. Do not call from the sink. */
uint32_t rlfl_zcontrol(const rlfl *g);
/** @brief The last error, or "". */
const char *rlfl_error(const rlfl *g);

#ifdef __cplusplus
}
#endif

#endif
