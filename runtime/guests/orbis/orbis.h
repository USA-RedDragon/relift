/**
 * @file orbis.h
 * @brief The PlayStation 4 guest layer (the PS4 profile of the shared
 * "orbis" guest): the guest address space and its allocator, the system
 * library calls served high-level by NID, the x86-64 miss hook that binds
 * computed calls through the lifted function table, the Jaguar CPUID mask
 * and the program start. Registers are reached only through x64.h.
 *
 * Loaded programs sit at RL_ORBIS_IMAGE_BASE. The rest of the space is cut
 * into zones by fractions of its size S: the kernel zone [S/256, S/128)
 * holds thread blocks, the mmap zone [S/128, S/2) holds sceKernelMmap
 * mappings, the stack zone [S/2, 3S/4) holds thread stacks, and the import
 * stub window starts at 15S/16 (addresses with no memory behind them that
 * the miss hook answers).
 */
#ifndef RELIFT_ORBIS_H
#define RELIFT_ORBIS_H

#include "core.h"
#include "x64.h"

#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** @brief The guest page: the granule of mapping and of sceKernelMmap alignment. */
#define RL_ORBIS_PAGE 0x4000ull
/** @brief Where relift-orbis loads relocatable programs. */
#define RL_ORBIS_IMAGE_BASE 0x400000ull
/** @brief Bytes of one import stub address. */
#define RL_ORBIS_STUB_SIZE 16ull
/** @brief Processors sysconf reports: the Jaguar cores of the console. */
#define RL_ORBIS_CPUS 8u

/** @brief FreeBSD errno values the layer returns. */
enum {
    RL_ORBIS_EPERM = 1, RL_ORBIS_ENOENT = 2, RL_ORBIS_ESRCH = 3, RL_ORBIS_EINTR = 4, RL_ORBIS_EIO = 5,
    RL_ORBIS_ENXIO = 6, RL_ORBIS_E2BIG = 7, RL_ORBIS_EBADF = 9, RL_ORBIS_ECHILD = 10, RL_ORBIS_EDEADLK = 11,
    RL_ORBIS_ENOMEM = 12, RL_ORBIS_EACCES = 13, RL_ORBIS_EFAULT = 14, RL_ORBIS_EBUSY = 16, RL_ORBIS_EEXIST = 17,
    RL_ORBIS_EXDEV = 18, RL_ORBIS_ENODEV = 19, RL_ORBIS_ENOTDIR = 20, RL_ORBIS_EISDIR = 21, RL_ORBIS_EINVAL = 22,
    RL_ORBIS_ENFILE = 23, RL_ORBIS_EMFILE = 24, RL_ORBIS_ENOTTY = 25, RL_ORBIS_EFBIG = 27, RL_ORBIS_ENOSPC = 28,
    RL_ORBIS_ESPIPE = 29, RL_ORBIS_EROFS = 30, RL_ORBIS_EPIPE = 32, RL_ORBIS_EDOM = 33, RL_ORBIS_ERANGE = 34,
    RL_ORBIS_EAGAIN = 35, RL_ORBIS_ENOTSOCK = 38, RL_ORBIS_ENOBUFS = 55, RL_ORBIS_ENAMETOOLONG = 63, RL_ORBIS_ENOTEMPTY = 66, RL_ORBIS_ETIMEDOUT = 60,
    RL_ORBIS_ENOSYS = 78, RL_ORBIS_EOVERFLOW = 84, RL_ORBIS_EOPNOTSUPP = 45, RL_ORBIS_ENOTSUP = 91
};

/** @brief FreeBSD mmap protection bits (Orbis adds the GPU bits 0x10 read and 0x20 write). */
enum { RL_ORBIS_PROT_READ = 1, RL_ORBIS_PROT_WRITE = 2, RL_ORBIS_PROT_EXEC = 4, RL_ORBIS_PROT_GPU_READ = 0x10, RL_ORBIS_PROT_GPU_WRITE = 0x20 };

/** @brief FreeBSD mmap flags the layer understands. */
enum {
    RL_ORBIS_MAP_SHARED = 0x1, RL_ORBIS_MAP_PRIVATE = 0x2, RL_ORBIS_MAP_FIXED = 0x10, RL_ORBIS_MAP_NORESERVE = 0x40,
    RL_ORBIS_MAP_STACK = 0x400, RL_ORBIS_MAP_NOSYNC = 0x800, RL_ORBIS_MAP_ANON = 0x1000, RL_ORBIS_MAP_NOCORE = 0x20000,
    RL_ORBIS_MAP_ALIGN_SHIFT = 24
};

/** @brief What a block of the guest map is, kept in its rl_vm tag. */
enum { RL_ORBIS_TAG_FREE = 0, RL_ORBIS_TAG_MMAP = 1, RL_ORBIS_TAG_FILE = 2, RL_ORBIS_TAG_STACK = 3, RL_ORBIS_TAG_GUARD = 4, RL_ORBIS_TAG_KERNEL = 5, RL_ORBIS_TAG_IMAGE = 6 };

/** @brief One system library import: the PLT slot the loader fills with the address of the export of this NID. */
typedef struct rl_orbis_import {
    /** @brief Guest address of the 8-byte slot. */
    uint64_t slot;
    /** @brief The NID (relift-orbis nid::nid). */
    uint64_t nid;
    /** @brief The library the file names, or NULL. */
    const char *library;
    /** @brief The module the file names, or NULL. */
    const char *module;
} rl_orbis_import;

/** @brief One guest thread. */
typedef struct rl_orbis_thread rl_orbis_thread;

/** @brief A call from the guest into a host function: the context, the guest memory and the six integer argument registers. */
typedef struct rl_orbis_call {
    /** @brief The calling thread's context. */
    rl_ctx *c;
    /** @brief The guest window. */
    uint8_t *mem;
    /** @brief RDI, RSI, RDX, RCX, R8, R9 at the call. */
    uint64_t a[6];
    /** @brief Set by a function that ended the process or thread (a pending record is set; RAX is not written). */
    bool leave;
    bool raw;
    bool pipe_sigpipe;
    struct {
        uint64_t handler;
        uint32_t flags, mask[4], number;
        uint32_t return_mask[4];
        bool has_return_mask, lwp;
    } wait_signal;
} rl_orbis_call;

/** @brief A host function served by NID; the value goes to RAX. */
typedef uint64_t rl_orbis_hle_fn(rl_orbis_call *k);

/** @brief Guest profiles a handler can serve. */
enum {
    RL_ORBIS_HLE_PS4 = 1u << 0,
    RL_ORBIS_HLE_PS5 = 1u << 1,
    RL_ORBIS_HLE_BOTH = RL_ORBIS_HLE_PS4 | RL_ORBIS_HLE_PS5,
};

/** @brief One implemented system function and its import binding policy. */
typedef struct rl_orbis_hle {
    /** @brief The NID of the name. */
    uint64_t nid;
    /** @brief The symbol name. */
    const char *name;
    /** @brief The host function. */
    rl_orbis_hle_fn *fn;
    /** @brief NULL accepts the symbol from any library. */
    const char *library;
    /** @brief Inclusive mask of RL_ORBIS_HLE_PS4 and RL_ORBIS_HLE_PS5. */
    unsigned profiles;
} rl_orbis_hle;

/** @brief The implemented functions, sorted by NID. */
extern const rl_orbis_hle rl_orbis_hle_table[];
/** @brief Entries in rl_orbis_hle_table. */
extern const size_t rl_orbis_hle_count;

/** @brief Looks a NID up in the table; NULL when it is not implemented. */
const rl_orbis_hle *rl_orbis_hle_find(uint64_t nid);
/** @brief Writes the eleven-character text of a NID plus a NUL into out (12 bytes). */
void rl_orbis_nid_text(uint64_t nid, char out[12]);
/** @brief The NID a text of eleven characters names, false when it is malformed. */
bool rl_orbis_nid_parse(const char *text, uint64_t *nid);

/** @brief Sets the address bits the next rl_orbis_init asks for (at least 34; the default is 40). */
void rl_orbis_set_bits(unsigned bits);
/** @brief Sets a function rl_orbis_stop calls with the report's kind and text before the process stops (tests). */
void rl_orbis_set_stop_hook(void (*hook)(const char *kind, const char *text));
/** @brief Whether every byte of [addr, addr + n) is mapped. */
bool rl_orbis_mapped(uint64_t addr, uint64_t n);
/** @brief Runs the destructors of the thread's pthread keys after it ended or at process exit. */
void rl_orbis_run_key_destructors(rl_ctx *c, rl_orbis_thread *t);

/** @brief Starts the guest: core, address space, file system root (app0 may be NULL), memory. Returns 0 or -1. */
int rl_orbis_init(const char *app0);
/** @brief The guest address space. */
rl_vm *rl_orbis_vm(void);
/** @brief The guest window (guest address 0). */
uint8_t *rl_orbis_mem(void);
/** @brief The address bits the space has. */
unsigned rl_orbis_bits(void);
/** @brief Start of the import stub window. */
uint64_t rl_orbis_stub_base(void);
/** @brief The address nothing returns to, the target of the thread return stub. */
uint64_t rl_orbis_thread_return_address(void);
/** @brief The address a host-started guest call returns to. */
uint64_t rl_orbis_host_return(void);
/** @brief First address of the mmap zone. */
uint64_t rl_orbis_mmap_lo(void);
/** @brief End of the mmap zone. */
uint64_t rl_orbis_mmap_hi(void);

/** @brief Maps [addr, addr + len) at a fixed place for a loader (rounds len up), zero filled, tag RL_ORBIS_TAG_IMAGE. Returns 0 or a FreeBSD errno. */
int rl_orbis_map_fixed(uint64_t addr, uint64_t len, uint32_t prot);
/** @brief Sets the protection of an already mapped loader range. Returns 0 or a FreeBSD errno. */
int rl_orbis_protect(uint64_t addr, uint64_t len, uint32_t prot);
/** @brief mmap: sets *out and returns 0, or returns a FreeBSD errno. */
int rl_orbis_mmap(uint64_t addr, uint64_t len, int prot, int flags, int fd, int64_t off, uint64_t *out);
/** @brief munmap: 0 or a FreeBSD errno. */
int rl_orbis_munmap(uint64_t addr, uint64_t len);
/** @brief madvise: 0 or a FreeBSD errno. */
int rl_orbis_madvise(uint64_t addr, uint64_t len, int advice);
/** @brief Allocates len bytes (rounded up to pages) from zone [lo, hi) with a tag; returns the address or 0. */
uint64_t rl_orbis_alloc(uint64_t len, uint64_t align, uint64_t lo, uint64_t hi, uint32_t tag, uint32_t prot);
/** @brief Allocates kernel-zone memory (thread blocks, TLS, argument blocks). Returns the address or 0. */
uint64_t rl_orbis_kernel_alloc(uint64_t len);
/** @brief Releases a block the allocator gave out. */
void rl_orbis_release(uint64_t addr, uint64_t len);
/** @brief Allocates a stack of size bytes with a guard page below it; returns its base or 0. */
uint64_t rl_orbis_stack_alloc(uint64_t size);
/** @brief Frees a stack and its guard. */
void rl_orbis_stack_free(uint64_t base, uint64_t size);

/** @brief Copies n guest bytes at addr out; false when any is not mapped. */
bool rl_orbis_read(uint64_t addr, void *dst, size_t n);
/** @brief Copies n bytes into guest memory at addr; false when any is not mapped. */
bool rl_orbis_write(uint64_t addr, const void *src, size_t n);
/** @brief Reads a NUL-terminated guest string of fewer than n bytes; false when unmapped or too long. */
bool rl_orbis_read_cstr(uint64_t addr, char *dst, size_t n);
/** @brief Reads a guest 64-bit value; 0 when unmapped. */
uint64_t rl_orbis_ld64(uint64_t addr);

/** @brief The calling host thread's guest thread, NULL when it has none. */
rl_orbis_thread *rl_orbis_self(void);
#if defined(RL_X64_CLOSED_DEV)
void rl_orbis_closed_bind(rl_orbis_thread *t);
#endif
/** @brief The guest address of the thread's errno word. */
uint64_t rl_orbis_errno_addr(const rl_orbis_thread *t);
/** @brief The pthread_t handle of a thread. */
uint64_t rl_orbis_thread_handle(const rl_orbis_thread *t);
/** @brief Sets the calling thread's errno. */
void rl_orbis_set_errno(int e);
/** @brief The calling thread's errno. */
int rl_orbis_errno(void);
/** @brief Makes the calling host thread the main guest thread over t's context; returns it or NULL. */
rl_orbis_thread *rl_orbis_main_thread(uint64_t stack_size);
/** @brief The main thread's context. */
rl_ctx *rl_orbis_thread_ctx(const rl_orbis_thread *t);
/** @brief The initial stack pointer a thread gets (16-byte aligned, below the argument block it was given). */
uint64_t rl_orbis_thread_stack_top(const rl_orbis_thread *t);
/** @brief Joins and frees every thread still running at process exit. */
void rl_orbis_threads_reset(void);
/** @brief Sets the template a thread's TLS block is made from: the initial image, its size, the whole size and the alignment. */
void rl_orbis_set_tls_template(uint64_t init, uint64_t init_size, uint64_t size, uint64_t align);
/** @brief Sets the guest address of the program's proc param. */
void rl_orbis_set_proc_param(uint64_t addr);
/** @brief The proc param address, 0 when none. */
uint64_t rl_orbis_proc_param(void);

/** @brief Whether the process has exited, and with which status. */
bool rl_orbis_exited(int *status);
/** @brief Ends the process with status (runs the exit hook), as _exit does. */
void rl_orbis_exit(int status);
/** @brief Forgets that the process exited (tests). */
void rl_orbis_exit_reset(void);

/** @brief Binds the imports: each slot gets an address in the stub window, served by NID. Returns 0 or -1. */
int rl_orbis_bind_imports(const rl_orbis_import *imports, size_t count);
/** @brief The stub address of import i, 0 when there is none. */
uint64_t rl_orbis_stub_address(size_t i);
/** @brief Installs the miss hook (and the Jaguar CPUID mask): computed calls and import stubs. */
void rl_orbis_install_hooks(void);
/** @brief The miss hook (rl_x64_miss_hook): an import stub, a lifted entry, or a stop that names the target. */
rl_fn rl_orbis_miss(rl_ctx *c, uint64_t target);
/** @brief Calls guest code from host code on this thread's context with up to three arguments; returns RAX. */
uint64_t rl_orbis_call_guest(rl_ctx *c, uint64_t fn, uint64_t a0, uint64_t a1, uint64_t a2);
/** @brief Applies the Jaguar answer to one CPUID register: what rl_x64_set_cpuid_hook installs. */
uint32_t rl_orbis_jaguar_cpuid(uint32_t leaf, uint32_t sub, unsigned reg, uint32_t value);
/** @brief Stops the process with a named report: kind, then the text. */
_Noreturn void rl_orbis_stop(const char *kind, const char *fmt, ...) RL_PRINTF(2, 3);

/** @brief Opens the file system: app0 is the host folder /app0 maps to (NULL: none). */
int rl_orbis_fs_init(const char *app0);
/** @brief Closes every guest descriptor but the standard ones. */
void rl_orbis_fs_reset(void);
/** @brief Set the PS5 download mount metadata before launch; zero or invalid metadata disables it. */
void rl_orbis_download_mount_configure(const char *title_id, uint64_t declared_size);
/** @brief Fill a mapping until EOF. Return a negative FreeBSD errno even on failure after partial progress. */
int64_t rl_orbis_fd_pread(int fd, void *buf, size_t n, uint64_t off);
/** @brief Delivers pending unblocked signals of the calling thread. */
void rl_orbis_signals_deliver(rl_ctx *c);

/** @brief One segment of a program to place in guest memory. */
typedef struct rl_orbis_segment {
    /** @brief Guest address (page aligned). */
    uint64_t addr;
    /** @brief Size in memory. */
    uint64_t size;
    /** @brief The initial bytes, or NULL for zeros. */
    const uint8_t *data;
    /** @brief Bytes of data. */
    uint64_t data_size;
    /** @brief RL_ORBIS_PROT_* bits. */
    uint32_t prot;
} rl_orbis_segment;

/** @brief Pixel requirements. A combined sampler uses set 1 binding 3; 3D selects its image dimension. */
#define RL_ORBIS_PS_POSITION_XY 1u
#define RL_ORBIS_PS_TEXTURE 2u
#define RL_ORBIS_PS_NO_LIVE_INPUTS 4u
#define RL_ORBIS_PS_3D 8u
#define RL_ORBIS_PS_2D_ARRAY (1u << 29)
#define RL_ORBIS_PS_INLINE_SAMPLER (1u << 31)
#define RL_ORBIS_PS_COMBINED_SAMPLER 16u
/** @brief GFX10 32_AR exports red and alpha in X and Y, both proven defined. */
#define RL_ORBIS_PS_AR_TO_RG 32u

/** @brief Stage 2: unmodified PRIM and lane-local POS0. Draw must prove one nonempty wave. */
#define RL_ORBIS_GS_VERTEX_PASSTHROUGH 1u
#define RL_ORBIS_PS_FLAT_PARAM0 64u
#define RL_ORBIS_PS_PARAM0_ZW 128u
#define RL_ORBIS_PS_PERSP_PARAM0 256u
/** @brief Dense MRT outputs; requires a separate attachment mapping for each format nibble. */
#define RL_ORBIS_PS_MRT 512u
#define RL_ORBIS_PS_INDIRECT 1024u
/** @brief Full spatial fragment quads with parity checked by the AOT module. */
#define RL_ORBIS_PS_QUAD_CONTROL 2048u
/** @brief AOT proof of one draw-uniform branch enclosing descriptor loads
 * and a single perspective sample, rejoining before export. */
#define RL_ORBIS_PS_GUARDED_JOIN 4096u
#define RL_ORBIS_PS_DX10_CLAMP 8192u
#define RL_ORBIS_PS_DISCARD 16384u
#define RL_ORBIS_PS_POSITION_DISCARD_MRT (RL_ORBIS_PS_POSITION_XY | RL_ORBIS_PS_MRT | RL_ORBIS_PS_DISCARD | RL_ORBIS_PS_DX10_CLAMP)
#define RL_ORBIS_PS_DISCARD_LOAD (RL_ORBIS_PS_DISCARD | RL_ORBIS_PS_NO_LIVE_INPUTS | RL_ORBIS_PS_TEXTURE | RL_ORBIS_PS_COMBINED_SAMPLER)
#define RL_ORBIS_PS_DISCARD_GRAD (RL_ORBIS_PS_DISCARD_LOAD | RL_ORBIS_PS_DX10_CLAMP)
#define RL_ORBIS_PS_DISCARD_LOD (RL_ORBIS_PS_DISCARD | RL_ORBIS_PS_TEXTURE | RL_ORBIS_PS_COMBINED_SAMPLER)
#define RL_ORBIS_PS_PROJECTED 32768u
#define RL_ORBIS_PS_QUAD_PERMUTE 65536u
#define RL_ORBIS_PS_PARAM1 131072u
#define RL_ORBIS_PS_MULTIPLIER 262144u
#define RL_ORBIS_PS_DECLARED_PARAMS (31u << 19)
#define RL_ORBIS_PS_LAST_EXTRA_PARAM (31u << 24)
#define RL_ORBIS_PS_ARITHMETIC (1u << 30)

/** @brief Proven S_LOAD_DWORDX8 then S_BUFFER_LOAD_DWORDX4/8 path. Offsets
 * in bytes, indices in dwords. Kinds 0,1,2 add zero, (user & mask) << left,
 * (user >> right) << left respectively to the second immediate. */
typedef struct rl_orbis_descriptor_path {
    uint32_t user_pair, scalar_byte_offset, buffer_word, buffer_byte_offset, words;
    uint32_t offset_kind, offset_user, offset_mask, offset_right, offset_left;
} rl_orbis_descriptor_path;

enum { RL_ORBIS_SNAPSHOT_IMAGES = 128, RL_ORBIS_SNAPSHOT_WORDS = 1024,
       RL_ORBIS_STRUCTURED_IMAGES = RL_ORBIS_SNAPSHOT_IMAGES, RL_ORBIS_STRUCTURED_WORDS = 1536 };

typedef struct rl_orbis_draw_test {
    uint32_t source, value, equal;
} rl_orbis_draw_test;

typedef struct rl_orbis_draw_path {
    const rl_orbis_draw_test *tests;
    uint32_t path_count;
} rl_orbis_draw_path;

typedef struct rl_orbis_sample {
    uint32_t image_sgpr, dimension, inline_sampler[4], allow_skipped;
    bool query_lod, depth_compare, constant_sampler, literal_word3, lod_clamp;
    uint32_t path_id;
    bool computed_sampler;
    const uint32_t (*image_ids)[8];
} rl_orbis_sample;

/** @brief Version 1 proves unmodified descriptors. A nonzero guard is the
 * one-based user index that must differ from guard_value before any read. */
typedef struct rl_orbis_indirect {
    size_t row;
    uint32_t version;
    rl_orbis_descriptor_path image, sampler;
    uint32_t guard, guard_value;
    uint32_t inline_sampler[4];
    uint32_t load_count;
    struct {
        uint32_t root_sgpr, byte_offset, words, dst_sgpr;
        uint32_t guard_sgpr_plus1, guard_value, guard_when_equal;
    } loads[8];
    rl_orbis_sample samples[4];
    struct {
        uint8_t buffer_root_sgpr, index_sgpr, image_root_sgpr, image_byte_offset;
        uint8_t image_halves[2];
    } sampler_vsharp;
    /** @brief Version 8 only: exact scalar extent and load_count image bindings, including zero. */
    uint32_t shadow_words;
    const rl_orbis_sample *extended_samples;
    /** @brief Version 9 compares pixel source IDs; 10 compares a loaded source with an immediate. Bypass on equality iff set. */
    bool snapshot_equal;
    /** @brief Version 11 compares (loaded source & guard_mask) with guard_value. */
    uint32_t guard_mask;
} rl_orbis_indirect;
#define RL_ORBIS_GS_PARAM0 2u
#define RL_ORBIS_GS_FLAT_PARAM0 RL_ORBIS_GS_PARAM0
#define RL_ORBIS_GS_RAW_BUFFER 4u
#define RL_ORBIS_GS_PARAM0_ZW 8u
#define RL_ORBIS_GS_POS0_ONLY 32u
#define RL_ORBIS_VS_PACKED 16u
#define RL_ORBIS_VS_IMAGE 32u
#define RL_ORBIS_VS_PARAM1 64u
#define RL_ORBIS_VS_POINT_SIZE 128u
#define RL_ORBIS_VS_DENSE_PARAMS 0x4000u
/** @brief POS1 control: clip, cull, constant layer, constant viewport or both indices. */
#define RL_ORBIS_VS_CONSTANT_POS 0x70000u
#define RL_ORBIS_VS_LAYER 0x07F80000u
#define RL_ORBIS_VS_VIEWPORT 0x78000000u
/** @brief POS1.z comes from the draw user SGPR indexed in bits 19..23. */
#define RL_ORBIS_VS_USER_ROUTE 0x80000000u
#define RL_ORBIS_GS_EXTRA_PARAMS 0x1F00u
#define RL_ORBIS_GS_CLIP_COUNT 0xE000u

/** @brief Version 1: one to four indexed fetches. For N fetches, the packed ABI holds N V#s,
 * N vertex/instance selectors and N scalar byte offsets. The shader key retains the declared user count.
 * Version 2: at least six users, with word pair 0 rooting 64-byte constant reads. Kind 0 reads
 * the root directly, kind 1 follows a pointer at root_offset, and kind 2 reads a V# there.
 * Version 2 loop V# slots may select user words 2:3 via constant_pair instead of 0:1.
 * Version 5: explicit dword counts for two full reads and one kind 3 four-word
 * read through a pointer at root_offset. Each still occupies a 64-byte slot. */
typedef struct rl_orbis_vertex_tables {
    uint32_t version, attr_pair, desc_pair, count;
    uint32_t attr_word[4], dst_sel[4];
    uint32_t constant_count;
    struct { uint32_t kind, root_offset, offset; } constant[4];
    uint32_t indexed;
    uint32_t global_slot, global_channel, global_rows;
    uint32_t indexed_constant_words;
    uint32_t indexed_narrow_mask;
    uint32_t indexed_constant_dst;
    uint32_t global_stride;
    uint32_t constant_words[4];
    uint32_t loop_nodes, loop_count;
    struct { uint32_t slot, start, body_nodes; } loops[8];
    uint32_t global_index;
    uint32_t global_pointer_offset;
    uint32_t constant_pair[4];
} rl_orbis_vertex_tables;

/** @brief One-based sources: 1..32 user SGPRs, 33 onward earlier snapshot words.
 * Zero index or guard means absent. Offset = byte_offset + (index value << shift). */
typedef struct rl_orbis_pixel_load {
    uint32_t root, words, byte_offset, index, shift, guard, value, equal;
    bool buffer;
    uint32_t inner_guard, inner_value, inner_equal;
} rl_orbis_pixel_load;

/** @brief RDNA F32 compare opcode and two snapshot sources (zero selects literal bits). */
typedef struct rl_orbis_pixel_comparison {
    uint32_t op, left, right, left_bits, right_bits;
} rl_orbis_pixel_comparison;

/** @brief Guard UINT32_MAX selects predicate[value]. Nonzero second op means AND. */
typedef struct rl_orbis_pixel_predicate {
    rl_orbis_pixel_comparison terms[2];
} rl_orbis_pixel_predicate;

/** @brief Direct eight-word S# image resource. Operations 1..4: OR, UMIN, UMAX, ADD. */
typedef struct rl_orbis_pixel_write {
    uint32_t sgpr, binding, op, width, dim;
} rl_orbis_pixel_write;

typedef struct rl_orbis_trig_bank {
    const uint8_t *cos_zstd, *sin_zstd;
    size_t cos_bytes, sin_bytes;
    size_t (*decode)(void *, size_t, const void *, size_t);
} rl_orbis_trig_bank;

/** @brief Immutable PS5 shader and its exact draw-state key. Source is diagnostic only. */
typedef struct rl_orbis_graphics {
    const uint32_t *code, *spv;
    size_t code_bytes, spv_bytes;
    /** @brief Stage 1 is pixel. Match RSRC1 bits 0x8ff000 and wave size 32 or 64. */
    uint32_t stage, user_sgprs, rsrc1_mode, ps_input_addr, color_format, wave_size;
    uint64_t source;
    /** @brief Stage 1: RL_ORBIS_PS_* flags. Stage 2: RL_ORBIS_GS_* flags, zero for a single triangle. */
    uint32_t requirements;
    /** @brief GS raw byte window: one-based user indices, base=(pair<<shift)&low48, bytes=(word>>right)<<left. */
    uint32_t raw_pair, raw_base_lshift, raw_size_word, raw_size_rshift, raw_size_lshift;
    /** @brief Additional constructed NGG windows with the same five fields. Zero pair ends the list. */
    uint32_t raw_extra[7][5];
    /** @brief gfx103 SPI_SHADER_PGM_RSRC1_PS.DX10_CLAMP: 0 unused, 1 clear, 2 set. */
    uint32_t dx10_clamp_key;
    /** @brief Direct unshifted V#s at user words 4*n..4*n+3, bit n set, lowest named by raw_pair. */
    uint32_t raw_quads;
    uint32_t formatted_fetch;
    struct { uint32_t user_pair, pointer_offset, value_offset; } multiplier;
    /** @brief Only formatted_fetch=2. Static catalog C compiles against this header;
     * earlier designated initializers supply NULL, not a serialized record of a different size. */
    const rl_orbis_vertex_tables *tables;
    /** @brief Alternate NGG vertex module retaining every dense parameter export. */
    const uint32_t *param_spv;
    size_t param_spv_bytes;
    const char *param_error;
    /** @brief Nibble per location, stage 1 reads and stage 2/3 exports. */
    uint32_t param_channels[4];
    const uint32_t *rect_param_spv;
    size_t rect_param_spv_bytes;
    const char *rect_param_error;
    bool local_native_center;
    bool texture_explicit_lod;
    uint32_t shader_mask;
    const rl_orbis_pixel_load *pixel_loads;
    uint32_t pixel_load_count;
    bool depth_compare_sample;
    uint32_t flat_params;
    bool pixel_store;
    uint32_t store_pair, store_offset;
    uint16_t typed_end[8];
    uint32_t packed_inputs;
    const rl_orbis_pixel_predicate *pixel_predicates;
    uint32_t pixel_predicate_count;
    /** @brief NGG X8 and X2 one-based root pairs and offsets, then scalar, indirect and indexed offsets.
     * UINT32_MAX instead tags a key partition: one-based X2 root, pointer and X8 byte offsets, vertex count, zero, zero. */
    uint32_t ngg_wide[7];
    uint8_t logexp_abi;
    uint32_t depth_format;
    /** @brief Compiled uniform guard/index expressions (bit 31, excluding UINT32_MAX).
     * Inputs are valid user or earlier snapshot words only. The computed uint32_t index
     * plus the byte immediate must fit below 2^20, be aligned, and the complete read
     * must pass the descriptor, mapped span and attachment checks. */
    bool (*pixel_eval)(uint32_t, const void *, bool (*)(const void *, uint32_t, uint32_t *), uint32_t *);
    const rl_orbis_draw_path *pixel_paths;
    uint32_t pixel_path_count;
    uint32_t write_count;
    rl_orbis_pixel_write writes[2];
    bool unit_depth_samples;
    const rl_orbis_trig_bank *trig;
    /** @brief Checked pixel v1: version, site count, extension version (zero), SPIR-V words,
     * ordered (root SGPR, byte offset, DWORD count) triples, then low/high FNV-1a64 of
     * all preceding words followed by SPIR-V, little endian. No frozen descriptors in v1. */
    struct rl_orbis_checked_pixel *checked;
} rl_orbis_graphics;

/** @brief One per immutable checked row. The emitter supplies data, words and optional profile.
 * The runtime owns the zero-initialized validation cache for that row's lifetime. */
typedef struct rl_orbis_checked_pixel {
    const uint32_t *data;
    size_t words;
    const rl_orbis_graphics *owner;
    atomic_uint state;
    atomic_bool alias_reported;
    /** @brief Profile 1: scalar-only CB0. FNV-1a64 over profile, mask, stage, users, mode,
     * inputs, format, depth, wave, requirements, code word count, whole table, code and module. */
    uint32_t profile, color_mask;
    uint64_t binding;
} rl_orbis_checked_pixel;

typedef struct rl_orbis_missing_data {
    uint64_t addr, size;
    const char *message;
    size_t message_size;
} rl_orbis_missing_data;

typedef struct rl_orbis_image_range {
    uint64_t addr, size;
} rl_orbis_image_range;

typedef struct rl_orbis_image_segment {
    uint64_t addr, size;
    uint32_t prot;
} rl_orbis_image_segment;

typedef struct rl_orbis_image {
    uint64_t base;
    const rl_orbis_image_segment *segments;
    size_t segment_count;
    rl_orbis_image_range eh_frame_hdr, eh_frame;
} rl_orbis_image;

typedef struct rl_orbis_tls_template {
    uint64_t addr, init_size;
    uint64_t size, offset;
} rl_orbis_tls_template;

/** @brief Everything the start needs of a lifted program. */
typedef struct rl_orbis_program {
    /** @brief Name for reports. */
    const char *name;
    /** @brief The host folder /app0 maps to, or NULL. */
    const char *app0;
    /** @brief The loaded segments. */
    const rl_orbis_segment *segments;
    /** @brief Number of segments. */
    size_t segment_count;
    /** @brief The entry point. */
    uint64_t entry;
    /** @brief The PT_TLS initial image address, its size, the whole TLS size and alignment (zero when none). */
    uint64_t tls_init, tls_init_size, tls_size, tls_align;
    const rl_orbis_tls_template *tls_templates;
    size_t tls_count;
    uint64_t tls_extent, tls_max_align;
    /** @brief The proc param address, or 0. */
    uint64_t proc_param;
    uint64_t stack_guard;
    uint64_t progname;
    const rl_orbis_missing_data *missing_data;
    size_t missing_data_count;
    /** @brief The PLT slots to fill. */
    const rl_orbis_import *imports;
    /** @brief Number of imports. */
    size_t import_count;
    /** @brief The lifted units and the guest range their code covers. */
    const rl_unit *const *units;
    /** @brief Number of units. */
    uint32_t unit_count;
    /** @brief The code range [code_lo, code_hi). */
    uint64_t code_lo, code_hi;
    /** @brief The program's arguments. */
    const char *const *argv;
    /** @brief Number of arguments. */
    int argc;
    /** @brief The main thread's stack size, 0 for the default. */
    uint64_t stack_size;
    /** @brief PS5 gfx10.3 programs need RDNA2 compute. Leave false for PS4. */
    bool gfx10;
    /** @brief Trusted AOT kernels and their exclusive windows, valid for the entire run. */
    const struct rl_orbis_compute *kernels;
    size_t kernel_count;
    /** @brief Graphics variants selected by stage, code bytes and register state. */
    const rl_orbis_graphics *graphics;
    size_t graphics_count;
    const rl_orbis_image *images;
    size_t image_count;
    /** @brief Optional linked entry unit, selected only if the exact window was reserved. */
    const rl_unit *native_unit;
    bool whole_image;
    const rl_orbis_indirect *indirect;
    size_t indirect_count;
} rl_orbis_program;

const rl_orbis_image *rl_orbis_find_image(const rl_orbis_program *p, uint64_t addr);
const rl_orbis_image *rl_orbis_staged_image(uint64_t addr);

/** @brief Runs a program from its entry until it exits; returns its exit status (64 and up: the start failed). */
int rl_orbis_run(const rl_orbis_program *p);

#endif
