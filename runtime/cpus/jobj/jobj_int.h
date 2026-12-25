/**
 * @file jobj_int.h
 * @brief jobj's private state: the heap, the side tables, the lock word layout and the helpers the source files
 * share. Nothing outside runtime/cpus/jobj includes it, except jobj's own tests.
 *
 * Lock word (the u32 at object offset 4). Its low two bits are the shape:
 * - shape 0, neutral: bit 2 set means the object has an identity hash, held in bits 31..3 (29 bits); bit 2 clear
 *   means no hash was asked for yet and bits 31..3 are zero. A new object's lock word is 0.
 * - shape 1, thin lock (2b-2): bits 31..16 the owner thread's index, bits 15..2 the recursion count less one.
 *   Locking a hashed object inflates it instead, so the hash is never lost.
 * - shape 2, inflated (2b-2): bits 31..2 the index of a monitor record, which keeps the hash when there is one.
 * - shape 3 is unused.
 * 2b-1 only writes shape 0: its single-threaded monitor stubs keep their state in a side table.
 */
#ifndef RELIFT_JOBJ_INT_H
#define RELIFT_JOBJ_INT_H

#include <relift/jobj.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** @brief The first byte objects may use: references below it would alias null. */
#define JOBJ_HEAP_START 8u
/** @brief Object and block alignment and size granule. */
#define JOBJ_ALIGN 8u

/** @brief Lock word fields (see the file comment). */
#define JOBJ_LW_SHAPE_MASK 3u
#define JOBJ_LW_NEUTRAL 0u
#define JOBJ_LW_THIN 1u
#define JOBJ_LW_INFLATED 2u
#define JOBJ_LW_HASHED (1u << 2)
#define JOBJ_LW_HASH_SHIFT 3u

/** @brief Class init states (rl_j_class_state.init). */
enum jobj_init_state {
    JOBJ_INIT_NONE = 0,
    JOBJ_INIT_RUNNING = 1,
    JOBJ_INIT_DONE = 2,
    JOBJ_INIT_FAILED = 3,
};

/** @brief An open-addressing map from a nonzero u32 key to a u64 value. */
typedef struct jobj_map {
    uint32_t *keys;
    uint64_t *vals;
    uint32_t cap;
    uint32_t count;
} jobj_map;

/** @brief One frame of a stack trace the walker reported. */
typedef struct jobj_frame {
    const rl_j_class *cls;
    const char *method;
    const char *file;
    int32_t line;
} jobj_frame;

/** @brief A throwable's stack trace, kept in host memory beside the object. */
typedef struct jobj_trace {
    uint32_t count;
    jobj_frame frames[];
} jobj_trace;

/** @brief jobj's private part of an environment. */
struct rl_j_thread {
    /** @brief The value of the Thread object's handle field; the main thread is 1. */
    uint32_t handle;
    bool interrupted;
};

/** @brief A task queued by rl_j_post. */
typedef struct jobj_task {
    rl_j_task *fn;
    void *user;
    uint64_t at_ms;
    uint64_t seq;
} jobj_task;

/** @brief jobj's global state. */
typedef struct jobj_state {
    const rl_j_program *prog;
    const rl_j_library *lib;
    rl_j_config cfg;
    uint8_t *base;
    /** @brief Non-NULL when jobj allocated the region itself (cfg.heap_base NULL). */
    uint8_t *owned;
    /** @brief Usable bytes: the heap limit rounded down to JOBJ_ALIGN. */
    uint32_t limit;
    /** @brief Bump pointer: bytes at and above top were never handed out. */
    uint32_t top;
    /** @brief Bytes of live objects (allocated and not freed), alignment included. */
    uint64_t used;
    /** @brief Bytes counted by rl_j_heap_reserve. */
    uint64_t reserved;
    /** @brief Head of the free list (a block: u32 size then u32 next), 0 for none. */
    uint32_t free_head;
    /** @brief The OutOfMemoryError made at init, thrown when an allocation does not fit. */
    rl_j_ref oome;
    rl_j_env main_env;
    struct rl_j_thread main_priv;
    uint32_t thread_count;
    uint32_t next_handle;
    /** @brief Interned String per program string constant, 0 until first use. */
    rl_j_ref *string_cache;
    /** @brief The intern table: String references hashed by their String.hashCode, open addressing. */
    rl_j_ref *intern;
    uint32_t intern_cap;
    uint32_t intern_count;
    /** @brief Class table names hashed for forName: indexes into prog->classes plus 1, open addressing. */
    uint32_t *names;
    uint32_t names_cap;
    /** @brief mirror reference to class id. */
    jobj_map mirrors;
    /** @brief Stub monitors: object to (owner handle << 32 | recursion count). */
    jobj_map monitors;
    /** @brief Throwable to jobj_trace * (stack traces). */
    jobj_map traces;
    /** @brief ExceptionInInitializerError to the exception its <clinit> threw (the cause). */
    jobj_map causes;
    /** @brief Global roots: slot i holds handle i + 1's reference with bit 32 set, 0 when free. */
    uint64_t *roots;
    uint32_t root_cap;
    uint32_t root_count;
    /** @brief xorshift state for identity hashes (a fixed seed, so runs repeat). */
    uint32_t hash_state;
    /** @brief Library classes found by name at init; NULL when the program lacks one. */
    const rl_j_class *cloneable, *serializable, *error, *clone_not_supported, *instantiation_exc,
        *illegal_access_exc, *illegal_argument;
    jobj_task *tasks;
    uint32_t task_count;
    uint32_t task_cap;
    uint64_t task_seq;
    uint32_t suspend_depth;
} jobj_state;

extern jobj_state jobj_g;

/** @brief Allocates size bytes (rounded up to JOBJ_ALIGN) of zeroed memory with cls's id in the header; 0 with
 * OutOfMemoryError pending when it does not fit. Runs no class initializer. */
rl_j_ref jobj_alloc(rl_j_env *e, const rl_j_class *cls, uint64_t size);
/** @brief Returns object r's block to the free list (the collector's sweep, and tests). */
void jobj_free(rl_j_ref r);
/** @brief The size in bytes of object r's block, alignment included. */
uint32_t jobj_object_size(rl_j_ref r);
/** @brief Size of an array of length n of class cls, alignment included; UINT64_MAX when it overflows. */
uint64_t jobj_array_bytes(const rl_j_class *cls, uint64_t n);

/** @brief Whether an instance of s is assignable to t (JVM checkcast rules). */
bool jobj_assignable(const rl_j_class *s, const rl_j_class *t);
/** @brief Class cls by binary name with slashes, NULL when the table lacks it. */
const rl_j_class *jobj_find_class(const char *name, size_t len);
/** @brief Whether cls is java.lang.Error or a subclass. */
bool jobj_is_error(const rl_j_class *cls);
/** @brief Writes cls's name with dots (Class.getName) into buf of size cap, NUL terminated. */
void jobj_dotted_name(const rl_j_class *cls, char *buf, size_t cap);

/** @brief Throws a new cls whose message is printf-formatted; the message stays short (256 bytes). */
void jobj_throw_fmt(rl_j_env *e, const rl_j_class *cls, const char *fmt, ...);
/** @brief The exception its <clinit> threw for an ExceptionInInitializerError, 0 when none is known. */
rl_j_ref jobj_init_cause(rl_j_ref eiie);
/** @brief The stack trace rl_j_fill_stack_trace kept for throwable t, NULL when none. */
const jobj_trace *jobj_stack_trace(rl_j_ref t);

/** @brief Reads and writes a u32 or reference field at byte offset off of object r. */
static inline uint32_t jobj_get32(rl_j_ref r, uint32_t off)
{
    uint32_t v;
    memcpy(&v, jobj_g.base + r + off, sizeof v);
    return v;
}

static inline void jobj_set32(rl_j_ref r, uint32_t off, uint32_t v) { memcpy(jobj_g.base + r + off, &v, sizeof v); }

/** @brief The map operations: get returns false when key is absent; put adds or replaces; del removes. */
bool jobj_map_get(const jobj_map *m, uint32_t key, uint64_t *val);
bool jobj_map_put(jobj_map *m, uint32_t key, uint64_t val);
void jobj_map_del(jobj_map *m, uint32_t key);

/** @brief Decodes length bytes of modified UTF-8 into out (room for length units); returns the unit count. Also
 * takes standard 4-byte UTF-8 as a surrogate pair; a malformed byte decodes as U+FFFD. */
uint32_t jobj_mutf8_decode(const char *bytes, uint32_t length, uint16_t *out);
/** @brief Bytes of the modified UTF-8 form of count units, without a terminator. */
size_t jobj_mutf8_length(const uint16_t *chars, uint32_t count);
/** @brief String.hashCode of count units. */
int32_t jobj_string_hash(const uint16_t *chars, uint32_t count);

#endif
