/**
 * @file nvn_module.h
 * @brief The shader modules of the game's translated programs: made once per
 * program from the build's shader table, found by the program's key.
 */
#ifndef RELIFT_NVN_MODULE_H
#define RELIFT_NVN_MODULE_H

#include "nvn_vk.h"

/** @brief The specialization constant id of a fragment program's alpha test compare function (the translator's ALPHA_FUNC_SPEC). */
#define ALPHA_FUNC_SPEC 0x400u
#define VERTEX_PULL_SPEC 0x460u
#define VERTEX_PULL_SLOTS 3u
#define PUSH_VERTEX_RANGES 80u
/** @brief The specialization constant id of a fragment program's own alpha to coverage, its samples (the translator's A2C_SPEC). */
#define A2C_SPEC 0x401u
/** @brief The A2C_SPEC value that has the program store every sample's bit (the translator's A2C_FULL). */
#define NVN_A2C_FULL 0xffffffffu

/**
 * @brief The A2C_SPEC value of a draw of a program that computes alpha to coverage itself, from the draw's alpha to
 * coverage (nvn_pipe_key.alpha_to_coverage, 0 when off) and whether the host's own is the console's for it
 * (nvn_a2c_native, where the program leaves the mask alone: 0). The program declares gl_SampleMask, which Vulkan leaves
 * undefined in an invocation that does not store it, and RADV then drops every sample of some programs (Scarlet's
 * deferred lighting: a grey world), so a draw without alpha to coverage stores all ones (NVN_A2C_FULL), the
 * rasterizer's own coverage.
 */
static inline uint32_t nvn_a2c_spec_value(uint32_t a2c, bool native)
{
    if (a2c)
        return native ? 0 : a2c;
    return NVN_A2C_FULL;
}
/** @brief The specialization constant id of a Switch 1 program's SR_Y_DIRECTION, the bits of 1.0 or -1.0 (the translator's Y_DIRECTION_SPEC). */
#define Y_DIRECTION_SPEC 0x402u
/** @brief Fragment raster sample count for Maxwell pixel queries. */
#define PIXLD_COUNT_SPEC 0x403u
/** @brief The first specialization constant id of a fetch's texture kind (the translator's TEXTURE_FETCH_KIND_SPEC). */
#define NVN_FETCH_KIND_SPEC 0x500u
/** @brief The value of a fetch kind constant that has the program read the kind at run time (KIND_AT_RUN_TIME). */
#define NVN_KIND_AT_RUN_TIME 3u
/** @brief The alpha test function that always passes (NVNalphaFunc ALWAYS), the one a queue starts with. */
#define NVN_ALPHA_ALWAYS 8u

/** @brief The set and binding of the compute back end's mesh buffer (the translator's GUEST_MEMORY_SET and BINDING). */
#define NVN_MESH_BUFFER_SET 3u
#define NVN_MESH_BUFFER_BINDING 2u

/** @brief A translated program as a shader module, with what its interface uses. */
typedef struct nvn_module {
    char key[65];
    int stage;
    /** @brief Its stable identity (nvn_shader_id), set when the module is entered in the table. */
    nvn_shader_id id;
    /** @brief The index in the table by serial, from 1; the id is the serial shifted left four bits. */
    uint32_t serial;
    /** @brief The live VkShaderModule, or NULL while none is made; nvn_module_acquire and nvn_module_release own it. */
    VkShaderModule handle;
    /** @brief The acquirers of handle; at zero the last release destroys it. */
    uint32_t refs;
    /** @brief The handle was made by the caller (nvn_module_wrap) and is never destroyed or remade. */
    bool external;
    /** @brief User banks (bit n: c[3 + n]) and driver banks (bit n: c[n]) the program reads. */
    uint32_t user, driver;
    /** @brief Input locations (vertex attributes) the program reads. */
    uint32_t inputs;
    uint32_t vertex_pulls;
    /** @brief Bindings of set 2 the program declares (bit n: binding n, for n < 32), and whether it has others. */
    uint32_t texture_bindings;
    bool images, other_sets;
    /** @brief The program reads or writes the compute back end's mesh buffer (set NVN_MESH_BUFFER_SET, binding NVN_MESH_BUFFER_BINDING). */
    bool mesh_buffer;
    /** @brief Words of its trace buffer (NVN_IFACE_TRACE); 0 without fault reporting or tracing. */
    uint32_t trace_words;
    /** @brief A CUDA kernel's static shared bytes (NVN_IFACE_SHARED_DECLARED), when has_shared_declared. */
    uint32_t shared_declared;
    bool has_shared_declared;
    /**
     * @brief Storage buffer slots (bit k: slot k of its stage, from its interface records) the program reaches through
     * element k of its stage's slot array (set 1 binding nvn_slot_binding(stage)) instead of a buffer device address.
     */
    uint32_t storage_slots;
    /** @brief It declares its stage's slot array: every element is then bound, to a blank buffer past storage_slots. */
    bool slot_array;
    /** @brief It searches the pool table (set NVN_POOL_SET, nvn_pools.c). */
    bool pools;
    /**
     * @brief A compute program's bases (the translator's compute_base_binding): base j is reached through set 1
     * binding NVN_SLOT_BINDING_BASE + j, a storage buffer over the memory from the address in c[0] at byte
     * cbase[j]; ncbase of them.
     */
    uint16_t cbase[NVN_STORAGE_SLOTS];
    uint32_t ncbase;
    /** @brief It reads the compute base table (set 1 binding NVN_COMPUTE_BASE_TABLE_BINDING). */
    bool cbase_table;
    /** @brief Its translation stores through 64-bit global addresses (NVN_IFACE_GLOBAL_STORE). */
    bool global_store;
    /** @brief Those stores also mark their pages in the written-page bitmap (the record's second word is 1). */
    bool marks_pages;
    /** @brief The paths of those stores that mark no page (the record's offset, NVN_UNMARKED_*). */
    uint32_t unmarked_stores;
    /**
     * @brief Every store through a built address is at an address its NVN_IFACE_STORE_RANGE records give at
     * dispatch (the NVN_IFACE_GLOBAL_STORE record's spec is 1).
     */
    bool store_ranged;
    /** One straight-line entry point with an unconditional physical 32-bit store. */
    bool store_word;
    /** Every physical store targets the first word addressed by c[1].xy. Not proof that it executes. */
    bool store_c1_word;
    /** @brief The replay told the pool span waits whether it reaches memory without an address (nvn_span_learn). */
    bool span_learned;
    /** @brief The replay told them whether its stores are affine from its storage slots (span_learn_affine). */
    bool span_affine_learned;
    /**
     * @brief It stores through its storage slot or compute base descriptors (NVN_IFACE_BOUND_STORE), and each such
     * write marks its pages in the written-page bitmap (the record's second word is 1).
     */
    bool bound_store, bound_marked;
    /** @brief The program stores to guest memory: nvn_spirv_stores of its SPIR-V. */
    bool stores_guest;
    /** @brief Some of those writes are atomics (nvn_spirv_writes): the program's bindings may be atomically accessed. */
    bool atomics_guest;
    /** @brief Some of those writes are plain stores or copies (nvn_spirv_writes), not only atomics. */
    bool plain_stores_guest;
    /** @brief Its translation reads texture handles from registers (NVN_IFACE_REGISTER_HANDLES). */
    bool register_handles;
    /** @brief Its register handles all come from NVN_IFACE_HANDLE_LOAD records (or bank sources): none untraced. */
    bool handles_traced;
    /** @brief Output locations the program declares (a vertex program's varyings). */
    uint32_t outputs;
    /** @brief The program writes the Layer or the ViewportIndex built-in (a geometry program's layered output). */
    bool writes_layer, writes_viewport;
    bool span_incompatible, affine_span, span_depth_unused;
    /** @brief It has an input at a location decorated Flat (taken from the provoking vertex). */
    bool flat_inputs;
    /** @brief It reads the PrimitiveId built-in. */
    bool reads_primitive_id;
    /** @brief The program has the alpha test (ALPHA_FUNC_SPEC), and reads the fixed-state push constants. */
    bool alpha_test, fixed_push;
    /**
     * @brief The transform feedback buffers it captures to (bit i: buffer i, from its NVN_IFACE_XFB records) and
     * each one's stride in bytes.
     */
    uint32_t xfb_mask;
    uint32_t xfb_stride[4];
    /** Upper end (exclusive) of native outputs in each record. Zero if not proven. */
    uint32_t xfb_end[4];
    /**
     * @brief The memory path (NVN_IFACE_XFB_MEMORY; 0 bytes when it does not take it): the bytes of a record, the
     * records of an input primitive, and each buffer's layout select bytes (0xff: a word left as it is).
     */
    uint32_t xfb_record, xfb_slots, xfb_topology;
    /**
     * @brief A geometry program run as a compute shader (NVN_IFACE_GS_COMPUTE): the words of a row of its
     * rasterized output (0 when it is not one), the vertices an invocation may emit, its invocations per input
     * primitive and its output topology.
     */
    uint32_t gs_row_words, gs_max_vertices, gs_invocations, gs_topology;
    /** @brief A compute program whose stores set the written-word mask (NVN_IFACE_WORD_MASK). */
    bool word_mask;
    uint8_t xfb_select[4][512];
    /** @brief The program computes the console's alpha to coverage mask itself (A2C_SPEC). */
    bool a2c;
    /** @brief The program reads SR_Y_DIRECTION (Y_DIRECTION_SPEC). */
    bool y_direction;
    /** @brief The program queries raster sample count or positions (PIXLD_COUNT_SPEC). */
    bool pixld_count;
    /** @brief Its interface records (nvn_shader_iface), as many as the translation has. */
    nvn_iface_rec *recs;
    uint32_t nrecs;
    /**
     * @brief Variants by a mask of locations: of a fragment program, with the inputs there demoted to constants
     * (nvn_spirv_demote_inputs); of a vertex program, with outputs added there (nvn_spirv_add_outputs).
     */
    struct {
        uint32_t mask;
        VkShaderModule handle;
        uint32_t refs;
    } variants[8];
    uint32_t nvariants;
    /** @brief For a fragment program: 0 not checked yet, 1 some input is not a 32-bit float scalar or vector, 2 all are. */
    uint8_t float_inputs;
    /** @brief The fragment reads raster X/Y or cannot prove that it reads only Z/W. */
    bool reads_frag_coord;
    /**
     * @brief The fragment program holds a Maxwell ordered pixel lock (NVN_IFACE_INTERLOCK), and its translation has the
     * PixelInterlockOrderedEXT execution mode; with the lock and without the mode the draw takes the fallback.
     */
    bool interlock, interlock_native;
    /**
     * @brief Conservative spans with provoking-vertex inputs: the flat vec4 input locations of a fragment program, and
     * whether it has another input than those, FragCoord and FrontFacing; a vertex program's plain vec4 outputs.
     */
    uint32_t span_flat, vec4_outputs;
    bool span_flat_refused, span_frag_w;
} nvn_module;


/**
 * @brief The stage (NVNshaderStage order, 0 vertex to 5 compute) of the
 * SPIR-V w (n words) from its entry point's execution model; false when it
 * has none.
 */
bool nvn_spirv_stage(const uint32_t *w, size_t n, int *stage);
nvn_shader_id nvn_module_tess_for(nvn_module *module, uint32_t parameters);
uint32_t *nvn_spirv_tess_modes(const uint32_t *words, size_t n, uint32_t parameters, size_t *out_n);

/**
 * @brief Whether the SPIR-V w (n words) can write guest memory: a store, a memory copy or an atomic that writes,
 * through a pointer of the PhysicalStorageBuffer, StorageBuffer or Uniform storage class, except into the compute
 * back end's mesh buffer (the layer's own). Image writes go to host images, not guest memory. True when memory runs
 * out, so a program is only ever taken as read-only when it is.
 */
bool nvn_spirv_stores(const uint32_t *w, size_t n);
/** @brief nvn_spirv_writes bits: a plain store or copy, and an atomic that writes. */
enum { NVN_WRITE_STORE = 1, NVN_WRITE_ATOMIC = 2 };
/**
 * @brief The kinds of guest memory write the SPIR-V w (n words) has, NVN_WRITE_* bits as nvn_spirv_stores counts them
 * (all of them: the scan does not stop at the first). NVN_WRITE_STORE when memory runs out.
 */
uint32_t nvn_spirv_writes(const uint32_t *w, size_t n);

/**
 * @brief The module of the program with key, made from the build's shader
 * table the first time: its bindings moved for stage (or, when stage is
 * negative, the stage its SPIR-V names), its banks, inputs and outputs read.
 * A program used in two stages (a mesh program of the compute back end is a
 * compute shader) has a module for each.
 * Safe from any thread. NULL, with the reason in why, when the table lacks
 * the program or the driver refuses the module.
 */
nvn_module *nvn_module_get(const char key[65], int stage, char *why, size_t why_n);
/** @brief Translates program key, missing from the table, as a draw would (nvn_xlate_missing); false names why it cannot. */
bool nvn_warm_translate_missing(const char *key, char *why, size_t why_n);
/**
 * @brief The module of program key for the warm-up: nvn_module_get, and a program the table lacks is translated as a draw's
 * would be (nvn_xlate_missing: kept bytes from programs/, the table's stamp and device, exact, persisted to added/).
 * NULL, with why, when the translator refuses it.
 */
/** @brief nvn_warm_module_get with the module lookup given (a test's stand-in, which needs no Vulkan device). */
nvn_module *nvn_warm_lookup(nvn_module *(*get)(const char key[65], int stage, char *why, size_t why_n), const char *key,
                            int stage, char *why, size_t why_n);
nvn_module *nvn_warm_module_get(const char *key, int stage, char *why, size_t why_n);
/** @brief The number of shader modules held (the diagnostic snapshot). */
uint32_t nvn_modules_held(void);

/**
 * @brief Appends to the n specialization constants in map and vals the ones a
 * draw of m with no texture bound sets: every handle's numeric kind float and
 * its dimension 2D. The values a draw sets for textures it binds replace them.
 */
void nvn_module_default_spec(const nvn_module *m, uint32_t *n, VkSpecializationMapEntry *map, uint32_t *vals);
/**
 * @brief The bits of SR_Y_DIRECTION for the window origin mode origin: -1.0 where the draw negates Y (the lower-left
 * origin, NVN's default), 1.0 for NVN_ORIGIN_UPPER_LEFT.
 */
uint32_t nvn_y_direction_bits(uint32_t origin);
/** @brief Appends m's Y_DIRECTION_SPEC, the device's current origin mode's value, when m reads SR_Y_DIRECTION. */
void nvn_module_origin_spec(const nvn_module *m, uint32_t *n, VkSpecializationMapEntry *map, uint32_t *vals);

/**
 * @brief The last stage before the rasterizer among a draw's programs mods (by NVNshaderStage, 0 vertex to 4
 * tessellation evaluation): the geometry program, else the tessellation evaluation one, else the vertex one (NULL
 * when there is none). The fragment program reads its outputs, and its Layer picks the layer drawn to.
 */
const nvn_module *nvn_module_last_stage(nvn_module *const mods[5]);

/**
 * @brief The fragment module of frag to draw with after vertex program vert:
 * frag itself when the vertex program writes every location frag reads, else
 * a variant of frag with the unwritten inputs demoted to the constants the
 * vertex stage leaves. NULL when it cannot be made.
 */
nvn_shader_id nvn_module_fragment_for(const nvn_module *vert, nvn_module *frag);
/**
 * @brief A copy of the SPIR-V w (n words) in which every Input variable at a location in mask is a Private variable
 * initialized to UNWRITTEN_VARYING (see nvn_priv.h), with no location. The host driver needs every fragment input
 * matched by an output of the vertex program; an input the vertex program does not declare reads what the vertex
 * stage leaves in its output buffer, the value the translator gives every generic output component before the
 * program stores it. Only 32-bit float scalars and vectors take it; any other type reads zero. Returns NULL when
 * memory runs out; *out_n is the new length. The input's decorations go with it, and access chains into it point into the Private storage class, so the result
 * is valid SPIR-V.
 */
uint32_t *nvn_spirv_demote_inputs(const uint32_t *w, size_t n, uint32_t mask, size_t *out_n);
/** @brief Whether every Input variable with a location in the SPIR-V w (n words) is a 32-bit float scalar or vector. */
bool nvn_spirv_float_inputs(const uint32_t *w, size_t n);
/**
 * @brief A copy of the SPIR-V w (n words) with one vec4 Output variable at each location in mask, initialized to
 * UNWRITTEN_VARYING (see nvn_priv.h) and never stored, added to the entry point's interface: what a fragment input
 * at that location reads on the console when the vertex program does not write it. NULL when w has no entry point or
 * memory runs out; *out_n is the new length.
 */
uint32_t *nvn_spirv_add_outputs(const uint32_t *w, size_t n, uint32_t mask, size_t *out_n);
/**
 * @brief The vertex module of vert to draw with before fragment program frag: vert itself when it writes every
 * location frag reads, else a variant with the missing outputs added (nvn_spirv_add_outputs), so the fragment program
 * keeps its own module and the library the warm-up made of it. NULL when vert is not a vertex program, an input of
 * frag is not a float, or the variant cannot be made.
 */
nvn_shader_id nvn_module_vertex_for(nvn_module *vert, nvn_module *frag);
/** @brief The vertex module prepared for a direct vertex-to-fragment link at warm-up. */
nvn_shader_id nvn_module_vertex_default(nvn_module *vert);
/**
 * @brief Sets out[0] and out[1] (the vertex and fragment modules) of a draw with programs mods so every fragment input
 * has an output: a vertex program alone before the fragment one gets the outputs it lacks (nvn_module_vertex_for);
 * otherwise, or when that cannot be made, the fragment program gets its inputs demoted (nvn_module_fragment_for).
 * False when neither can be made.
 */
bool nvn_module_link(nvn_module *const mods[5], nvn_shader_id out[5]);

/**
 * @brief The VkShaderModule of module id, made again from the build's shader table when it was destroyed, with one
 * more holder. Pair every call with nvn_module_release once the pipelines needing the handle exist. NULL when id is
 * unknown or the driver refuses the module. Safe from any thread.
 */
VkShaderModule nvn_module_acquire(nvn_shader_id id);
/** @brief Swizzle the raster stage's Position at emission, selected by its ViewportIndex. */
uint32_t *nvn_spirv_swizzle(const uint32_t *w, size_t n, const uint32_t *axes, uint32_t count, size_t *out_n);
/** @brief Caller-owned swizzled module, retaining the original stage's interface fixups. */
VkShaderModule nvn_module_swizzled(nvn_shader_id id, const uint32_t *axes, uint32_t count);

/** @brief Drops one holder of module id's handle; the last one destroys it (the id stays valid). */
void nvn_module_release(nvn_shader_id id);

/** @brief The program key of module id; false when id is unknown or names a module the caller made (nvn_module_wrap). */
bool nvn_module_key(nvn_shader_id id, char key[65]);

/** @brief Destroys every handle no pipeline creation holds: the ones made for a module and never used. */
void nvn_module_release_idle(void);

/** @brief The VkShaderModule handles live now (made and not yet destroyed), for the memory a run holds and for tests. */
uint32_t nvn_module_live_handles(void);

/** @brief The VkShaderModules made so far, first makes and remakes together. */
uint64_t nvn_module_handles_made(void);

/**
 * @brief An id for a VkShaderModule the caller made (a test's, or a layer's own): the module is never destroyed or
 * remade here, and the same handle always gets the same id. 0 when memory runs out.
 */
nvn_shader_id nvn_module_wrap(VkShaderModule m);
bool nvn_module_spans(nvn_shader_id id, bool affine, bool require_unused_depth);
int nvn_module_span_why(nvn_shader_id id, char *out, size_t size);
/** @brief Locations below this are the flat inputs the conservative span geometry program can carry. */
#define NVN_SPAN_FLAT_LOCATIONS 31u
/**
 * @brief A fragment program the span geometry program can feed with provoking-vertex values: inputs only at flat vec4
 * locations (set in *flat), FragCoord x and y and FrontFacing, and no depth output.
 */
bool nvn_module_span_flat(nvn_shader_id id, uint32_t *flat);
/** @brief A vertex program's vec4 outputs at single locations, with no component packing. */
uint32_t nvn_module_vec4_outputs(nvn_shader_id id);


/**
 * @brief Before a draw whose last stage before the rasterizer is last: notes its buffer 0 stride and, while a capture
 * is on and last captures, gathers the buffers it binds into *x and marks them written; through the memory path
 * (count vertices of primitive mode), makes the records' scratch. RL_OK or a stop.
 */
int nvn_xfb_draw_prepare(replay *r, const nvn_module *last, uint32_t mode, uint32_t count, nvn_xfb_draw *x);
/**
 * @brief The memory path's packing (nvn_xfb.c): each record of the slots in scratch that its program wrote goes, in
 * slot order, to buffer i at dst[i] + count[i] when the whole primitive fits every buffer of its stream (only words
 * whose layout select byte is not 0xff), and count[i] grows by the stride per captured vertex.
 */
void nvn_xfb_pack(const nvn_module *m, const uint8_t *scratch, uint32_t slots, uint8_t *dst[4], const uint64_t size[4],
                  uint32_t count[4]);
/** @brief The module of the program bound to stage s (nvn_draw.c); NULL when it cannot be had (the replay stopped). */
const nvn_module *nvn_draw_module(replay *r, uint32_t s);
/**
 * @brief The shared memory words a launch of CUDA kernel m gives it, for its translation's SHARED_SPEC, as the CUDA
 * driver sizes it: the static bytes its cubin declares (NVN_IFACE_SHARED_DECLARED) plus the launch's dynamic bytes,
 * rounded up to a word, at least one word. False when m has no declared size (not a CUDA kernel's translation, or a
 * table from before the record) or the total is more than limit bytes, the device's maxComputeSharedMemorySize.
 */
bool nvn_cuda_shared_words(const nvn_module *m, uint32_t dynamic, uint32_t limit, uint32_t *words);
/**
 * @brief The GPU range [*l, *h) the NVN_IFACE_STORE_AFFINE entry r[0..4] (part 0 to 4) writes from base at a dispatch
 * of dims (workgroup counts x, y, z then size x, y, z). 0 with the range, 1 when a count is zero (no write), -1 when it
 * cannot be computed (an offset that could wrap, a range that wraps).
 */
/**
 * @brief Whether m may reach guest memory no command names (pool span waits): it searches the pool table, stores or
 * loads through built addresses (NVN_IFACE_GLOBAL_STORE, NVN_IFACE_GLOBAL_MEMORY) or reads bindless handles. A pending
 * built-address read of a span being finalized reads freed pages, so loads count as stores do.
 */
bool nvn_span_module_wide(const nvn_module *m);
int nvn_affine_range(const nvn_iface_rec *r, uint64_t base, const uint32_t *dims, uint64_t *l, uint64_t *h);
/**
 * @brief The GPU address ranges [lo[i], hi[i]) m's stores through built addresses write at a dispatch whose c[0] is
 * c0 (c0_size bytes), whose c[1] is c1 (c1_size bytes; NULL for none) and whose workgroup counts x, y, z then
 * workgroup size x, y, z are dims (NULL when not known, an indirect dispatch), from its NVN_IFACE_STORE_RANGE and
 * NVN_IFACE_STORE_AFFINE records; the count, at most max. An affine entry gives [base + min, base + max + 1) over every
 * id below its count; a dispatch with a zero count writes nothing through it. UINT32_MAX when m's records do not hold
 * every such store (store_ranged), a record reads a bank other than c[0] and c[1] or past its end, an affine entry
 * has no dims or its 32-bit offset could wrap at these dims, a range wraps, or there are more than max.
 */
/** @brief Whether every load m makes through a built address has a NVN_IFACE_LOAD_RANGE or NVN_IFACE_LOAD_AFFINE
 * record (its NVN_IFACE_GLOBAL_MEMORY record's bank is 1, or it has none). */
bool nvn_loads_ranged(const nvn_module *m);
/**
 * @brief The GPU address ranges [lo[i], hi[i]) m's loads through built addresses read at a dispatch whose c[0] is c0
 * (c0_size bytes) and whose workgroup counts and size are dims (NULL when not known), from its NVN_IFACE_LOAD_RANGE
 * and NVN_IFACE_LOAD_AFFINE records; the count, at most max. UINT32_MAX when the records do not hold every such load
 * (nvn_loads_ranged), a record is past c0, an affine entry has no dims or could wrap, a range wraps, or there are
 * more than max.
 */
uint32_t nvn_load_ranges(const nvn_module *m, const uint8_t *c0, uint32_t c0_size, const uint32_t *dims, uint64_t *lo,
                         uint64_t *hi, uint32_t max);
/** @brief Where a compute program's ranged load takes its base: a compute uniform buffer slot's bound address, or a
 * storage slot's (nvn_span_load.from). */
#define NVN_SPAN_LOAD_UBO 0u
#define NVN_SPAN_LOAD_STORAGE 1u
/**
 * @brief A load range of a compute program for the pool span waits: the bound address of slot slot (from: UBO or
 * storage) plus [lo, hi] (inclusive), or, for an affine entry (affine), recs (its five NVN_IFACE_LOAD_AFFINE records)
 * from the storage slot's address.
 */
typedef struct nvn_span_load {
    uint8_t from, slot;
    bool affine;
    int64_t lo, hi;
    nvn_iface_rec recs[5];
} nvn_span_load;
/** @brief Most load ranges the pool span waits keep per program; a program with more is wide. */
#define NVN_SPAN_LOADS 16u
/**
 * @brief Whether a dispatch (workgroup counts and size dims) of a program with the nl load ranges ld reads nothing in
 * the n ranges [lo[i], hi[i]), from the compute uniform buffer addresses ubo (bit k of uknown: slot k is known) and
 * storage addresses ssbo (sknown) bound at it. False when a slot an entry needs is not known (a deferred bind reads
 * its array from guest memory at the replay, which the GPU may write), a range cannot be computed, or one reaches the
 * span.
 */
bool nvn_span_loads_clear(const nvn_span_load *ld, uint32_t nl, const uint64_t *ubo, uint32_t uknown,
                          const uint64_t *ssbo, uint32_t sknown, const uint32_t dims[6], const uint64_t *lo,
                          const uint64_t *hi, uint32_t n);
uint32_t nvn_store_ranges(const nvn_module *m, const uint8_t *c0, uint32_t c0_size, const uint8_t *c1,
                          uint32_t c1_size, const uint32_t *dims, uint64_t *lo, uint64_t *hi, uint32_t max);
/**
 * @brief The GPU bytes [*start, *start + *bytes) m's loads, stores and atomics through its compute base at c[0] byte
 * off reach at a dispatch whose c[0] is c0 (c0_size bytes), from its NVN_IFACE_BASE_RANGE record. False when the base
 * has no such record, m also reaches guest memory by address (a global, global store or bindless record), the base is
 * past c0 or the range wraps: the base may then be accessed anywhere past it.
 */
bool nvn_base_range(const nvn_module *m, const uint8_t *c0, uint32_t c0_size, uint32_t off, uint64_t *start,
                    uint64_t *bytes);

/** @brief Whether module m can write memory the guest reads: guest stores or atomics, images, global or bound stores, the mesh buffer. */
bool nvn_draw_module_writes(const nvn_module *m);

/**
 * @brief Whether a draw with no render target is unobservable on the console: its programs write no memory
 * (writes false), no counter query is open on its queue (counting) and no transform feedback captures (xfb). Such a
 * draw changes nothing the guest can read, so skipping it is exact.
 */
bool nvn_draw_unobservable(bool writes, bool counting, bool xfb);

/** @brief Draws skipped as unobservable (nvn_draw_unobservable) since the start. */
extern uint64_t nvn_draws_unobservable;

struct nvn_pipe_key;
/** @brief The draw's alpha to coverage step for fragment program frag on key k, for the tests. */
int nvn_draw_a2c_spec_for_test(replay *r, const nvn_module *frag, struct nvn_pipe_key *k);

#endif
