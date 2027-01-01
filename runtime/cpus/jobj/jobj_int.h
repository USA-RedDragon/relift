/**
 * @file jobj_int.h
 * @brief jobj's private state: the heap, the side tables, the lock word layout and the helpers the source files
 * share. Nothing outside runtime/cpus/jobj includes it, except jobj's own tests.
 *
 * Lock word (the u32 at object offset 4). Its low two bits are the shape:
 * - shape 0, neutral: bit 2 set means the object has an identity hash, held in bits 31..3 (29 bits); bit 2 clear
 *   means no hash was asked for yet and bits 31..3 are zero. A new object's lock word is 0.
 * - shape 1, thin lock: bits 31..16 the owner thread's lock id (rl_j_thread.lock_id), bits 15..2 the recursion
 *   count less one. Locking a hashed object inflates it instead, so the hash is never lost.
 * - shape 2, inflated: bits 31..2 the index of a monitor record (jobj_monitor), which keeps the hash when there is
 *   one.
 * - shape 3 is unused.
 * The lock word is only changed with atomic compare-and-swap.
 */
#ifndef RELIFT_JOBJ_INT_H
#define RELIFT_JOBJ_INT_H

#include <relift/jobj.h>
#include <relift/mutex.h>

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
#define JOBJ_LW_OWNER_SHIFT 16u
#define JOBJ_LW_COUNT_SHIFT 2u
#define JOBJ_LW_COUNT_MAX 0x3FFFu
#define JOBJ_LW_INDEX_SHIFT 2u

/** @brief Room for the references jobj's own C code holds across an allocation (multianewarray nests 255 deep). */
#define JOBJ_PINS 272u
/** @brief Monitor records per chunk of the monitor table, and chunks (so 4M records at most). */
#define JOBJ_MON_CHUNK 1024u
#define JOBJ_MON_CHUNKS 4096u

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

/** @brief The most frames a stack trace keeps (the Java default); frames past it are dropped. */
#define JOBJ_TRACE_MAX 1024u

/** @brief One frame of a stack trace: from a site (info set, line from its table) or from the walker (info NULL). */
typedef struct jobj_frame {
    const rl_j_class *cls;
    const char *method;
    const char *file;
    int32_t line;
    const rl_j_method_info *info;
} jobj_frame;

/**
 * @brief A throwable's stack trace, kept in host memory beside the object. Open (sites append) from the throwable's
 * creation until a handler takes it, closed after. A throwable with no entry has an open, empty trace.
 */
typedef struct jobj_trace {
    uint32_t count;
    uint32_t cap;
    bool closed;
    jobj_frame frames[];
} jobj_trace;

/**
 * @brief The lock and park layer under monitors, the collector's handshake and every wait: core's mutex and condition
 * variable (relift/mutex.h). All zero bytes is a valid unlocked lock: the mutex and condition variable are set up on
 * first use, so jobj_g and monitor records need no initializer.
 */
typedef struct jobj_lock {
    rl_mutex m;
    rl_cond c;
    uint32_t ready;
} jobj_lock;

void jobj_lock_take(jobj_lock *l);
void jobj_lock_give(jobj_lock *l);
/** @brief Waits on l's condition variable with l held, at most timeout_ns (negative: no limit); false on timeout. */
bool jobj_lock_wait(jobj_lock *l, int64_t timeout_ns);
/** @brief Wakes every waiter of jobj_lock_wait on l. */
void jobj_lock_wake(jobj_lock *l);
/** @brief Takes l when it is free; false otherwise. */
bool jobj_lock_try(jobj_lock *l);
/**
 * @brief Blocks e until jobj_unpark(e) or the Java clock (jobj_now_ns) reaches deadline_ns (0: no deadline); may return
 * early. In deterministic mode it gives the processor to the next runnable fiber instead of blocking the host thread.
 */
void jobj_park(rl_j_env *e, uint64_t deadline_ns);
/** @brief Wakes e from jobj_park, or makes its next jobj_park return at once. */
void jobj_unpark(rl_j_env *e);
/** @brief Wakes every registered environment. */
void jobj_unpark_all(void);

/** @brief Where a thread is for the collector's handshake (rl_j_thread.state). */
enum jobj_env_state {
    JOBJ_IN_JAVA = 0,
    JOBJ_OUTSIDE = 1,
    JOBJ_AT_SAFEPOINT = 2,
};

/** @brief How an environment came to be (rl_j_thread.kind). */
enum jobj_env_kind {
    JOBJ_KIND_MAIN = 0,
    JOBJ_KIND_STARTED = 1,
    JOBJ_KIND_ATTACHED = 2,
};

struct rl_fiber;

/** @brief jobj's private part of an environment. */
struct rl_j_thread {
    /** @brief The value of the Thread object's handle field; the main thread is 1. */
    uint32_t handle;
    bool interrupted;
    /** @brief The owner id in a thin lock word, 1 to 65535. */
    uint32_t lock_id;
    /** @brief enum jobj_env_state. */
    uint32_t state;
    /** @brief Set by jobj_unpark, taken by jobj_park. */
    uint32_t permit;
    rl_j_env *env;
    /** @brief enum jobj_env_kind. */
    uint32_t kind;
    /** @brief The Java priority, 1 to 10. */
    int32_t priority;
    /** @brief Set by rl_j_stop_all: the thread unwinds and runs no further Java code. */
    uint32_t stop;
    /** @brief The mutex and condition variable jobj_park blocks on. */
    jobj_lock park;
    /** @brief The core thread of a started thread on the default backend, NULL otherwise. */
    struct rl_thread *host;
    /** @brief Deterministic mode: the fiber, whether it waits in jobj_park, its deadline (0 none), whether it is in
     * the run queue and its place there, and the safepoints since it last gave the processor up. */
    struct rl_fiber *fiber;
    bool blocked;
    bool runnable;
    uint64_t deadline;
    uint64_t qseq;
    uint32_t slice;
    /** @brief Ended threads waiting for their host thread or fiber to be freed (jobj_reap). */
    struct rl_j_thread *zombie_next;
    /** @brief Set while rl_j_thread_start is still starting the host thread (jobj_reap keeps the zombie). */
    uint32_t starting;
    /** @brief The main thread only: rl_j_post queued a task; its next Object.wait returns (a spurious wakeup). */
    uint32_t post_wake;
    /** @brief The frame range of rl_j_frame_range: the first word and the CPU layer's pointer to the live top. */
    const void *frame_lo;
    const void *const *frame_top;
    uint32_t pin_count;
    rl_j_ref pins[JOBJ_PINS];
};

/** @brief A thread waiting on a monitor, in the monitor's wait set or entry queue; lives on the thread's stack. */
typedef struct jobj_waiter {
    rl_j_env *env;
    struct jobj_waiter *next;
    uint32_t notified;
} jobj_waiter;

/** @brief An inflated monitor. */
typedef struct jobj_monitor {
    rl_j_ref obj;
    /** @brief The identity hash, 0 when none was asked for. */
    uint32_t hash;
    jobj_lock lock;
    rl_j_env *owner;
    /** @brief Recursion count less one while owned. */
    uint32_t count;
    /** @brief Threads in wait (the wait set) and threads blocked entering, oldest first. */
    jobj_waiter *waiters;
    jobj_waiter *entrants;
} jobj_monitor;

/** @brief A task queued by rl_j_post. */
typedef struct jobj_task {
    rl_j_task *fn;
    void *user;
    uint64_t at_ms;
    uint64_t seq;
    /** @brief Deterministic mode: the scheduler woke the main thread for it already. */
    bool woke;
    /** @brief An Object.wait of the main thread returned early for it already. */
    bool seen;
} jobj_task;

/** @brief Deterministic mode: safepoints a thread runs before it gives the processor to another runnable one. */
#define JOBJ_DET_SLICE 64u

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
    jobj_lock task_lock;
    uint32_t suspend_depth;
    /** @brief The thread that called the outermost rl_j_suspend_all (NULL: a host thread jobj does not know). */
    rl_j_env *suspender;
    /** @brief The throwable a thread rl_j_stop_all ends unwinds with; no catch clause matches it. */
    rl_j_ref stop_exc;
    /** @brief Allocation, rl_j_heap_reserve and global roots; the side maps; the intern table and string cache. */
    jobj_lock heap_lock;
    jobj_lock map_lock;
    jobj_lock intern_lock;
    /** @brief Ended threads not freed yet (jobj_reap), guarded by env_lock. */
    struct rl_j_thread *zombies;
    /** @brief Deterministic mode (jobj.sched=deterministic): the running environment, the virtual clock in
     * nanoseconds, jobj.epoch_ms, and the next run-queue sequence number. */
    bool det;
    rl_j_env *det_cur;
    uint64_t vnow;
    uint64_t epoch_ms;
    uint64_t det_seq;
    /** @brief Threads waiting for another thread's class initializer (class.c wakes them when one ends). */
    uint32_t init_waiters;
    /** @brief Registered environments (the collector's handshake, interrupts, lock ids); guarded by env_lock. */
    jobj_lock env_lock;
    rl_j_env **envs;
    /** @brief Published atomically for Thread.activeCount and the uncontended monitor check. */
    uint32_t env_count;
    uint32_t env_cap;
    /** @brief One bit per JOBJ_ALIGN granule: set where an object starts. */
    uint64_t *alloc_bits;
    /** @brief One bit per granule: set on objects the running collection reached. */
    uint64_t *mark_bits;
    uint32_t bit_words;
    /** @brief Nonzero while a collection runs or waits for the other threads. */
    uint32_t gc_requested;
    jobj_lock gc_lock;
    /** @brief True inside a collection: allocation does not collect again. */
    bool collecting;
    /** @brief Completed collections (tests read it). */
    uint32_t gc_count;
    rl_j_ref *mark_stack;
    uint32_t mark_count;
    uint32_t mark_cap;
    bool mark_overflow;
    /** @brief The monitor table: index i is chunk i / JOBJ_MON_CHUNK; index 0 is never used. */
    jobj_lock mon_lock;
    jobj_monitor *mon_chunks[JOBJ_MON_CHUNKS];
    uint32_t mon_next;
    uint32_t *mon_free;
    uint32_t mon_free_count;
    uint32_t mon_free_cap;
    /** @brief Live monitor records (tests read it). */
    uint32_t mon_live;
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
/** @brief The allocation size of an RL_J_STRING_INLINE String whose count field is count_field. */
uint64_t jobj_inline_string_bytes(uint32_t count_field);

/** @brief Whether r is the start of an allocated object (bounds and alignment checked). */
bool jobj_is_object(rl_j_ref r);
/** @brief Runs a full collection for e (NULL from a thread with no environment); false when another thread ran one. */
bool jobj_collect(rl_j_env *e);

/** @brief Registers e (priv set by the caller) for the handshake, interrupts and a lock id; starts outside Java code.
 * Returns 0, or -1 when the ids or memory run out. */
int jobj_env_add(rl_j_env *e);
/** @brief Unregisters an ended thread and publishes it to jobj_reap in the same critical section. */
void jobj_env_remove(rl_j_env *e);
/** @brief Unregisters an environment still owned by the caller, e.g. after a failed spawn. */
void jobj_env_discard(rl_j_env *e);
/** @brief The registered environment whose lock id or Thread object is given, NULL when none. */
rl_j_env *jobj_env_by_lock_id(uint32_t id);
rl_j_env *jobj_env_by_thread(rl_j_ref thread);

/** @brief Keeps r alive across allocations made by jobj's own C code, until jobj_unpin; e may be NULL (no effect). */
static inline void jobj_pin(rl_j_env *e, rl_j_ref r)
{
    if (e && e->priv->pin_count < JOBJ_PINS)
        e->priv->pins[e->priv->pin_count++] = r;
}

static inline void jobj_unpin(rl_j_env *e, uint32_t n)
{
    if (e)
        e->priv->pin_count -= n < e->priv->pin_count ? n : e->priv->pin_count;
}

/** @brief The monitor record of an inflated lock word's index. */
jobj_monitor *jobj_monitor_at(uint32_t index);
/** @brief Frees the monitor record at index (the sweep). */
void jobj_monitor_free(uint32_t index);
/** @brief Whether the monitor at index has no owner, waiter or contender (the sweep may deflate it). */
bool jobj_monitor_idle(uint32_t index);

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
/** @brief The stack trace kept for throwable t, NULL when none (an open, empty trace). */
const jobj_trace *jobj_stack_trace(rl_j_ref t);
/** @brief Raises the preallocated OutOfMemoryError on e with a new open, empty trace. */
void jobj_throw_oome(rl_j_env *e);
/** @brief Writes frame f as OpenJDK's StackTraceElement.toString does (without the module part) into buf. */
void jobj_frame_text(const jobj_frame *f, char *buf, size_t cap);
/** @brief Prints throwable t as printStackTrace does: its toString line, then one "\tat " line per frame. */
void jobj_print_trace(rl_j_ref t, void (*line)(void *user, const char *text), void *user);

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
/** @brief Removes every entry whose key keep rejects, calling drop (when not NULL) with its value first. */
void jobj_map_filter(jobj_map *m, bool (*keep)(uint32_t key), void (*drop)(uint64_t val));
/** @brief Drops intern table entries the collection did not mark (the intern table is weak). */
void jobj_intern_sweep(bool (*live)(rl_j_ref r));

/** @brief Decodes length bytes of modified UTF-8 into out (room for length units); returns the unit count. Also
 * takes standard 4-byte UTF-8 as a surrogate pair; a malformed byte decodes as U+FFFD. */
uint32_t jobj_mutf8_decode(const char *bytes, uint32_t length, uint16_t *out);
/** @brief Stops every other registered thread at a safepoint for a collection by e (NULL: a thread with no
 * environment); jobj_world_start lets them go. */
void jobj_world_stop(rl_j_env *e);
void jobj_world_start(void);
/** @brief Takes a pending interrupt of e: clears it and throws InterruptedException; false when none. A thread
 * rl_j_stop_all ends gets the stop throwable instead (true). */
bool jobj_take_interrupt(rl_j_env *e);
/** @brief Whether e was interrupted or is being stopped (a blocking call returns). */
bool jobj_woken(rl_j_env *e);
/** @brief Parks e outside Java code until unparked or deadline_ns (0: none). */
void jobj_block(rl_j_env *e, uint64_t deadline_ns);
/** @brief Releases every monitor e holds, thin or inflated (a thread stop_all ends, a detach). */
void jobj_release_monitors(rl_j_env *e);
/** @brief Whether rl_j_stop_all is ending e. */
static inline bool jobj_stopping(rl_j_env *e) { return __atomic_load_n(&e->priv->stop, __ATOMIC_ACQUIRE) != 0; }
/** @brief Sets the stop throwable pending on e when it is being stopped; true when stopping. */
bool jobj_check_stop(rl_j_env *e);
/** @brief The Java clock in nanoseconds: rl_clock_ns, or the virtual clock in deterministic mode. */
uint64_t jobj_now_ns(void);
/** @brief A deadline for a wait that re-checks its condition by polling: now plus ms, 0 in deterministic mode (where
 * every wakeup is an unpark). */
uint64_t jobj_poll_deadline(uint32_t ms);
/** @brief Makes e the calling host thread's environment (rl_j_current). */
void jobj_set_current(rl_j_env *e);
/** @brief Declares jobj.sched and jobj.epoch_ms (rl_j_init does; tests call it to set them first). */
void jobj_declare_settings(void);
/** @brief Frees the environments, host threads and fibers of ended threads. */
void jobj_reap(void);
/** @brief When the first posted task is due, in nanoseconds on the Java clock (jobj_now_ns); UINT64_MAX when none. */
uint64_t jobj_post_due_ns(void);
/** @brief Whether a posted task came due that no Object.wait of the main thread returned for yet (marks them). */
bool jobj_post_notice(void);
/** @brief Whether e is held by rl_j_suspend_all (it waits at a safepoint or before re-entering Java code). */
bool jobj_held(rl_j_env *e);

/** @name The deterministic scheduler (sched.c), used only when jobj_g.det */
/** @{ */
/** @brief Makes the calling host thread's own stack the main environment's fiber; false when fibers are unavailable. */
bool jobj_det_init(void);
/** @brief jobj_park and jobj_unpark in deterministic mode. */
void jobj_det_park(rl_j_env *e, uint64_t deadline);
void jobj_det_unpark(rl_j_env *e);
/** @brief rl_j_post queued a task (any host thread): the scheduler looks at the queue again. */
void jobj_det_post(void);
/** @brief A safepoint, a yield: e gives the processor up when its slice is used (safepoint) or at once (yield). */
void jobj_det_safepoint(rl_j_env *e);
void jobj_det_yield(rl_j_env *e);
/** @brief Starts e (registered) as a new fiber running body(e); 0, or -1 when no stack can be had. */
int jobj_det_spawn(rl_j_env *e, void (*body)(rl_j_env *e));
/** @brief Ends the running fiber e (unregistered already): switches away for good. */
void jobj_det_exit(rl_j_env *e);
/** @brief Frees the fiber of an ended environment. */
void jobj_det_free(rl_j_env *e);
/** @} */
/** @brief Parks e outside Java code until the host clock reaches deadline_ns, an unpark or an interrupt; true when
 * e was interrupted. */
bool jobj_sleep_until(rl_j_env *e, uint64_t deadline_ns);
/** @brief The host clock deadline for a Java timeout of ms and ns from now; UINT64_MAX when it overflows. */
uint64_t jobj_deadline(int64_t ms, int32_t ns);

/** @brief Bytes of the modified UTF-8 form of count units, without a terminator. */
size_t jobj_mutf8_length(const uint16_t *chars, uint32_t count);
/** @brief String.hashCode of count units. */
int32_t jobj_string_hash(const uint16_t *chars, uint32_t count);

#endif
