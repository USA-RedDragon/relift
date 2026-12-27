/**
 * @file wasm.h
 * @brief The WebAssembly CPU layer's host side: the description of a lifted
 * module (generated with it by relift-wasm), instantiation and calls into
 * its exports. Lifted code uses only relift/wasm/abi.h.
 */
#ifndef RELIFT_WASM_H
#define RELIFT_WASM_H

#include <relift/wasm/abi.h>

/** @brief Kinds of exports and imports. */
enum { RL_WASM_FUNC = 0, RL_WASM_TABLE = 1, RL_WASM_MEMORY = 2, RL_WASM_GLOBAL = 3 };

typedef struct rl_wasm_export {
    const char *name;
    uint32_t kind;
    uint32_t index;
} rl_wasm_export;

/** @brief An import: a = type id (function), min (table, memory); b = max. */
typedef struct rl_wasm_import {
    const char *module;
    const char *name;
    uint32_t kind;
    uint32_t index;
    uint64_t a, b;
} rl_wasm_import;

typedef struct rl_wasm_module {
    uint32_t nfuncs;
    const rl_fn *funcs;
    const uint64_t *func_type;
    const uint64_t *func_frame;
    const uint32_t (*func_arity)[2];
    uint32_t nglobals;
    uint32_t ntables;
    const uint32_t (*table_lim)[2];
    int has_memory;
    uint64_t mem_min, mem_max;
    int mem_shared;
    uint32_t ndata;
    const uint8_t *const *data;
    const uint32_t *data_len;
    uint32_t nelems;
    const uint64_t *const *elem;
    const uint32_t *elem_len;
    uint32_t nexports;
    const rl_wasm_export *exports;
    uint32_t nimports;
    const rl_wasm_import *imports;
    int64_t start;
    int (*instantiate)(rl_ctx *c, uint8_t *mem);
    /** @brief Per-function parameter/result vector flags; NULL flags mean all scalar.
     * A non-NULL table means two words per internal value, and global high words after the low words.
     */
    const uint8_t *const (*func_wide)[2];
} rl_wasm_module;

/** @brief Value stack slots and call depth of a new context. */
#define RL_WASM_STACK_SLOTS (UINT64_C(1) << 22)
#define RL_WASM_DEPTH_MAX 20000u

/**
 * @brief A context and memory for m: the memory reserved at its largest size
 * with mem_min pages usable and zero, the tables empty, the globals zero.
 * Imported globals are set by the caller before rl_wasm_instantiate.
 */
RL_RUNTIME_API rl_ctx *rl_wasm_new(const rl_wasm_module *m, uint8_t **mem);
/**
 * @brief As rl_wasm_new for a module that imports its memory: the host's memory has pages pages now and grows to
 * max_pages at most. NULL when that memory does not fit the import's limits (unlinkable).
 */
RL_RUNTIME_API rl_ctx *rl_wasm_new_import(const rl_wasm_module *m, uint64_t pages, uint64_t max_pages, uint8_t **mem);
/**
 * @brief Another instance of m on the shared memory of with (an imported shared memory: the module a web worker
 * instantiates): its own globals, tables, value stack and dropped segments; the caller instantiates it and runs it
 * on its own host thread. NULL when with's memory is not shared.
 */
RL_RUNTIME_API rl_ctx *rl_wasm_new_sharing(const rl_wasm_module *m, const rl_ctx *with);
/** @brief A backing store owned by another runtime. Its wait queue and growth
 * operations must be shared by all agents, including non-lifted agents. */
typedef struct rl_wasm_memory_ops {
    uint32_t (*grow)(rl_ctx *, uint32_t);
    uint32_t (*wait)(uint64_t, uint64_t, uint64_t, uint64_t);
    uint32_t (*notify)(uint64_t, uint32_t);
} rl_wasm_memory_ops;
/** @brief Borrow a stable base address, with byte lengths. Returns one owned
 * reference. The host keeps the mapping alive through the final use. */
RL_RUNTIME_API struct rl_wasm_shared *rl_wasm_external_memory(uint8_t *base, uint64_t size, uint64_t max,
                                                             const rl_wasm_memory_ops *ops);
/** @brief Publish successful external growth, ignoring stale snapshots from other agents. */
RL_RUNTIME_API void rl_wasm_publish_size(rl_ctx *c, uint64_t size);
/** @brief Shared memory references outlive the originating instance (e.g. worker messages). */
RL_RUNTIME_API void rl_wasm_shared_retain(struct rl_wasm_shared *shared);
RL_RUNTIME_API void rl_wasm_shared_release(struct rl_wasm_shared *shared);
RL_RUNTIME_API rl_ctx *rl_wasm_new_on_memory(const rl_wasm_module *m, struct rl_wasm_shared *shared, uint8_t **mem);
/** @brief Free a stopped instance after its guest callbacks have been detached. */
RL_RUNTIME_API void rl_wasm_free(rl_ctx *c, uint8_t *mem);
/** @brief Runs the generated instantiation (globals, element and data segments) and the start function; the trap code. */
RL_RUNTIME_API int rl_wasm_instantiate(rl_ctx *c, uint8_t *mem);
/** @brief Calls func with packed arguments and copies packed results on success.
 * Scalars use one 64-bit word; vectors use two, low word first. Returns the trap code or 0.
 */
RL_RUNTIME_API int rl_wasm_call(rl_ctx *c, uint8_t *mem, uint32_t func, const uint64_t *args, uint64_t *results);
/** @brief Number of packed host words for a parameter list (0) or result list (1). */
static inline uint32_t rl_wasm_word_arity(const rl_wasm_module *m, uint32_t f, unsigned side)
{
    uint32_t n = m->func_arity[f][side], words = n;
    const uint8_t *wide = m->func_wide ? m->func_wide[f][side] : NULL;
    if (wide)
        for (uint32_t i = 0; i < n; i++)
            words += wide[i] != 0;
    return words;
}

/** @brief The index of export name of kind, or -1. */
RL_RUNTIME_API int64_t rl_wasm_export_index(const rl_wasm_module *m, const char *name, uint32_t kind);
/** @brief Sets element i of tb: v is 0 for null, else a function index plus one. */
RL_RUNTIME_API void rl_wasm_set_elem(rl_ctx *c, rl_wasm_table *tb, uint64_t i, uint64_t v);
typedef struct waiter rl_wasm_waiter;
RL_RUNTIME_API rl_wasm_waiter *rl_wasm_wait_async(uint8_t *mem, uint64_t a, uint32_t expected,
                                                 void (*wake)(void *), void *user);
RL_RUNTIME_API void rl_wasm_wait_cancel(rl_wasm_waiter *w);
/** @brief The message of trap code. */
RL_RUNTIME_API const char *rl_wasm_trap_message(uint32_t code);

/**
 * @brief Starts the WASI preview1 layer (uvwasi) for the program's argc
 * arguments argv, the environment envp (NULL-terminated "NAME=value"
 * strings) and npre preopened folders: guest path guest[i] is the host
 * folder host[i]. Stdin, stdout and stderr are the host's. 0 on success.
 */
RL_RUNTIME_API int rl_wasi_init(int argc, const char **argv, const char **envp, int npre, const char **guest,
                                const char **host);

/** A TCP capability supplied by the host. Zero connect listens; nonzero connects. */
typedef struct {
    const char *address;
    int port;
    int connect;
} rl_wasi_socket;

/** Like rl_wasi_init, also assigning socket descriptors after directory preopens. */
RL_RUNTIME_API int rl_wasi_init_sockets(int argc, const char **argv, const char **envp, int npre,
                                       const char **guest, const char **host, int nsock,
                                       const rl_wasi_socket *sockets);

#endif
