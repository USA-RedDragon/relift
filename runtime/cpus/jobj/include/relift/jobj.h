/**
 * @file jobj.h
 * @brief The Java object model shared by the lifted-code layers of Java bytecode guests (runtime/cpus/dalvik for
 * Android's DEX, runtime/cpus/jvm for Java ME class files): heap, objects, classes, strings, arrays, exceptions,
 * monitors, Java threads and the collector.
 *
 * jobj is a CPU-layer library: it sees runtime/core only and names no guest OS. Both guests resolve every reference
 * ahead of time, so lifted code never reads a constant pool or a DEX index at run time:
 * - a class is a `const rl_j_class *`, a descriptor the build emits into the program's class table;
 * - an instance field is a byte offset from the object (rl_j_obj), read and written with plain loads and stores after
 *   a null check;
 * - a static field is the address of its slot in the class's statics, behind rl_j_class_ready / rl_j_class_init;
 * - a direct, static, private or final method is a direct call of its lifted function, a virtual method is a vtable
 *   slot (rl_j_vcall_target) and an interface method an (interface, slot) pair (rl_j_icall_target);
 * - a string constant is an index into the program's string table (rl_j_string);
 * - a reference the build cannot resolve compiles to rl_j_throw_linkage.
 *
 * References are 32-bit (rl_j_ref): a byte offset into the heap region, 0 for null. Both bytecodes hold a reference
 * in one 32-bit register or stack slot, the heap stays below 4 GiB on every host (wasm32 included), and on the
 * Android guest the heap region lies in guest memory, so a native library reaches an object at heap guest base plus
 * the reference with no copy.
 *
 * Errors: a call that can throw leaves the exception in `e->exc` and returns 0 (or false, or NULL) for its value.
 * Lifted code tests `e->exc` after such a call and returns RL_PENDING to unwind to the handler the lifter wired from
 * the method's try table, where rl_j_exception_take collects it.
 *
 * Threads: a Java thread is a core runtime thread (rl_thread_spawn) whose CPU context points at its rl_j_env, unless
 * the guest installs another backend (rl_j_thread_backend; Android uses its Linux layer's threads so Java and native
 * code share them). Monitors use the host mutex and condition variable core already uses. With the setting
 * `jobj.sched=deterministic` every Java thread is a fiber of one host thread (core/fiber.h), exactly one runs, it
 * gives the processor up only at safepoints, and sleeps and timed waits use a virtual clock, so a run repeats exactly.
 *
 * Host threads (input, audio, a Looper) reach Java code through rl_j_attach, or through rl_j_post, which is the only
 * way in deterministic mode. The runtime menu and the guests' lifecycle pause and end Java code with
 * rl_j_suspend_all, rl_j_resume_all and rl_j_stop_all. Every Java time reading goes through rl_j_time_ms and
 * rl_j_time_ns.
 */
#ifndef RELIFT_JOBJ_H
#define RELIFT_JOBJ_H

#include <relift/abi_core.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @brief A reference: byte offset of the object in the heap region; 0 is null. */
typedef uint32_t rl_j_ref;

/** @brief A lifted method's code, cast by emitted C to the CPU layer's own function type. */
typedef void (*rl_j_code)(void);

/** @brief Bytes of the object header: class id (u32) then lock word (u32). */
#define RL_J_HEADER 8u
/** @brief Offset of an array's length (u32) from the object. */
#define RL_J_ARRAY_LENGTH 8u
/** @brief Offset of an array's first element from the object, for every element size. */
#define RL_J_ARRAY_DATA 16u

/** @brief Class flags (rl_j_class.flags). */
/**
 * @brief How a class library's java.lang.String holds its characters (rl_j_library.string_layout). jobj reads and
 * writes strings only through this description, so one runtime serves libraries with different layouts and none of
 * them is patched. Every String jobj creates (rl_j_string constants, rl_j_string_utf16, rl_j_string_mutf8, interned
 * strings) follows the library's layout, and the compact form is used whenever the content allows it, so a constant
 * and an equal string the program computed have the same representation and compare equal in library code.
 */
enum rl_j_string_layout {
    /**
     * @brief A char[] in string_value, with optional int offset and count fields (Java ME's CLDC classes and older
     * class libraries). The zero value, so a library that names no layout gets this one.
     */
    RL_J_STRING_CHARS = 0,
    /**
     * @brief A byte[] in string_value and a byte coder at string_coder: coder 0 holds one Latin-1 byte per character,
     * coder 1 two bytes per UTF-16 unit in host byte order (OpenJDK 9 and later with compact strings, as java.base
     * has). jobj writes coder 0 whenever every unit is at most 0xFF. string_hash_zero names the boolean hashIsZero
     * field when the library has one.
     */
    RL_J_STRING_BYTES_CODER = 1,
    /**
     * @brief The characters inside the String object itself, from byte string_data of the object (ART, as Android's
     * libcore expects): the int at string_count holds length << 1, with bit 0 set when the characters are UTF-16
     * units and clear when they are Latin-1 bytes. Such a String is a variable-size object of string_data plus its
     * character bytes; string_value, when the library declares it, stays null.
     */
    RL_J_STRING_INLINE = 2,
};

enum rl_j_class_flag {
    RL_J_CLASS_INTERFACE = 1u << 0,
    RL_J_CLASS_ABSTRACT = 1u << 1,
    RL_J_CLASS_FINAL = 1u << 2,
    RL_J_CLASS_ARRAY = 1u << 3,
    RL_J_CLASS_PRIMITIVE = 1u << 4,
    /** @brief Elements or instance fields hold references the collector traces. */
    RL_J_CLASS_REFS = 1u << 5,
    /** @brief A java.lang.ref.Reference subclass: its referent field is weak. */
    RL_J_CLASS_WEAK = 1u << 6,
    /** @brief Instances have a finalizer (unused until a guest needs finalize()). */
    RL_J_CLASS_FINALIZE = 1u << 7,
    /** @brief Has a static initializer (rl_j_class.clinit). */
    RL_J_CLASS_CLINIT = 1u << 8,
};

/** @brief Kinds of linkage errors (rl_j_throw_linkage). */
enum rl_j_linkage {
    RL_J_NO_CLASS = 1,
    RL_J_NO_FIELD,
    RL_J_NO_METHOD,
    RL_J_ABSTRACT_METHOD,
    RL_J_INCOMPATIBLE_CLASS_CHANGE,
    RL_J_ILLEGAL_ACCESS,
    RL_J_INSTANTIATION,
};

typedef struct rl_j_env rl_j_env;
typedef struct rl_j_class rl_j_class;

/** @brief One interface a class implements, with the class's code for each of the interface's methods, in order. */
typedef struct rl_j_itable {
    const rl_j_class *iface;
    const rl_j_code *slots;
} rl_j_itable;

/** @brief Mutable state of a class, emitted zeroed next to its descriptor. */
typedef struct rl_j_class_state {
    /** @brief 0 not initialized, 1 running, 2 initialized, 3 failed (enum is private to jobj). */
    uint32_t init;
    /** @brief The thread running the initializer while init is 1. */
    rl_j_env *init_thread;
    /** @brief The java.lang.Class object, created on first use and never collected. */
    rl_j_ref mirror;
} rl_j_class_state;

/**
 * @brief A class as the build resolved it. Emitted as constant data per program, in table order (rl_j_program); array
 * classes the program names are emitted like any other.
 */
struct rl_j_class {
    /** @brief Binary name with slashes ("java/lang/String"; arrays "[I", "[Ljava/lang/String;"). */
    const char *name;
    /** @brief Index in the program's class table; the value in an object's header. */
    uint32_t id;
    /** @brief enum rl_j_class_flag. */
    uint32_t flags;
    /** @brief Superclass, NULL for java.lang.Object, interfaces and primitives. */
    const rl_j_class *super;
    /** @brief All interfaces the class implements, its superclasses' included, for instanceof. */
    const rl_j_class *const *interfaces;
    uint32_t interface_count;
    /** @brief Instance size in bytes, header included; 0 for arrays, interfaces and primitives. */
    uint32_t size;
    /** @brief Arrays: the element class and the element size in bytes (1, 2, 4 or 8; 4 for references). */
    const rl_j_class *element;
    uint32_t element_size;
    /** @brief Offsets of the reference fields of an instance, superclasses' included; the collector traces them. */
    const uint32_t *refs;
    uint32_t ref_count;
    /** @brief Static fields: storage, its size, and the offsets of the reference slots in it (roots). */
    uint8_t *statics;
    uint32_t statics_size;
    const uint32_t *static_refs;
    uint32_t static_ref_count;
    /** @brief The virtual method table, superclasses' slots first. */
    const rl_j_code *vtable;
    uint32_t vtable_count;
    /** @brief Interface method tables, one per entry of interfaces. */
    const rl_j_itable *itables;
    /** @brief Runs <clinit>; NULL without one. */
    void (*clinit)(rl_j_env *e);
    /** @brief Runs the public no-argument constructor on obj (Class.newInstance); NULL without one. */
    void (*init0)(rl_j_env *e, rl_j_ref obj);
    rl_j_class_state *state;
};

/**
 * @brief Classes and offsets of the class library that jobj creates or reads itself. Every entry is required; the
 * build fills it from the program's library (Harmony libcore for Android, the CLDC classes for Java ME).
 */
typedef struct rl_j_library {
    const rl_j_class *object, *string, *klass, *thread, *throwable;
    const rl_j_class *weak_reference;
    const rl_j_class *array_z, *array_b, *array_c, *array_s, *array_i, *array_j, *array_f, *array_d;
    /**
     * @brief java.lang.String's field offsets: value, offset, count and hash, read as string_layout says (offset 0
     * marks an absent field).
     */
    uint32_t string_value, string_offset, string_count, string_hash;
    /** @brief java.lang.Throwable: String detailMessage; java.lang.ref.Reference: referent. */
    uint32_t throwable_message, reference_referent;
    /** @brief java.lang.Thread: the field that holds the thread's rl_j_env (an int handle jobj assigns). */
    uint32_t thread_handle;
    /** @brief Runs Thread.run() of a thread object (the body of rl_j_thread_start). */
    void (*thread_run)(rl_j_env *e, rl_j_ref thread);
    /** @brief The exceptions jobj throws, by java.lang name. */
    const rl_j_class *null_pointer, *arithmetic, *array_index, *array_store, *class_cast, *negative_size,
        *out_of_memory, *illegal_monitor_state, *interrupted, *illegal_thread_state, *class_not_found,
        *no_class_def_found, *no_such_field, *no_such_method, *abstract_method, *incompatible_class_change,
        *illegal_access, *instantiation, *exception_in_initializer, *stack_overflow;
    /** @brief enum rl_j_string_layout of java.lang.String. */
    uint32_t string_layout;
    /**
     * @brief Further String offsets the layout uses (0 when absent): the byte coder and the boolean hashIsZero of
     * RL_J_STRING_BYTES_CODER, and the first character byte of RL_J_STRING_INLINE.
     */
    uint32_t string_coder, string_hash_zero, string_data;
} rl_j_library;

/** @brief The program the build lifted: its class table, string table and library. */
typedef struct rl_j_program {
    const rl_j_class *const *classes;
    uint32_t class_count;
    /** @brief String constants as modified UTF-8 with their lengths in bytes; rl_j_string(e, i) interns entry i. */
    const char *const *strings;
    const uint32_t *string_lengths;
    uint32_t string_count;
    const rl_j_library *lib;
} rl_j_program;

/** @brief How Java threads run on host threads (rl_j_config.backend); NULL fields take the default. */
typedef struct rl_j_thread_backend {
    /** @brief Starts a host thread that calls body(e); returns 0 or -1 (OutOfMemoryError). */
    int (*spawn)(rl_j_env *e, void (*body)(rl_j_env *e));
    /** @brief Applies a Java priority (1 to 10) to e's host thread; advisory. */
    void (*priority)(rl_j_env *e, int priority);
} rl_j_thread_backend;

/** @brief Resource lookup (Class.getResourceAsStream): the bytes of name, or false when absent. */
typedef bool rl_j_resource_fn(void *user, const char *name, const uint8_t **data, size_t *len);

/** @brief Called for an exception no handler caught; the default prints its stack trace. Ends only that thread. */
typedef void rl_j_uncaught_fn(rl_j_env *e, rl_j_ref thread, rl_j_ref exc);

/**
 * @brief Describes one lifted method for stack traces, emitted by the build as constant data next to the class table.
 * Positions are in the method's own code units (DEX code units for Dalvik, bytecode byte offsets for class files); the
 * build sorts the line table by position and removes duplicate positions.
 */
typedef struct rl_j_method_info {
    const rl_j_class *cls;
    /** @brief Method name and descriptor ("run", "()V"), modified UTF-8. */
    const char *name;
    const char *descriptor;
    /** @brief Source file name from the class's debug data, NULL when absent. */
    const char *file;
    /** @brief Line table: pairs (position, line) sorted by position; a position maps to the last pair at or before it. */
    const uint32_t *lines;
    uint32_t line_count;
} rl_j_method_info;

/**
 * @brief A place in lifted code that can throw or that calls something that can: emitted as constant data, one per
 * site. Positions are the method's own code units: DEX code units for Dalvik, bytecode byte offsets for class files.
 * Lifted code passes it to rl_j_throw_at at a throw and to rl_j_unwind_site on the branch where a call it made
 * returned with an exception pending, so a trace costs nothing until something throws.
 */
typedef struct rl_j_site {
    const rl_j_method_info *method;
    /** @brief Position of the site in the method's code units. */
    uint32_t pos;
} rl_j_site;

/**
 * @brief Walks the CPU layer's frames of e for a stack trace: calls each(user, class, method name, source file,
 * line) from the innermost frame out. Line -1 means unknown: portable C has no return
 * addresses, so a CPU layer that records which method each of its frames runs (for example one method_info store per
 * call into a reserved frame slot) can name every frame but not its line. Exact lines come only from the sites of
 * rl_j_throw_at, rl_j_unwind_site and rl_j_catch_site. jobj calls it for Throwable.fillInStackTrace, for
 * Thread.getStackTrace and to complete a trace at rl_j_catch_site; it may be slow. Optional: without one, a trace holds
 * only the frames its sites recorded.
 */
typedef void rl_j_stack_walker(rl_j_env *e, void (*each)(void *user, const rl_j_class *cls, const char *method,
                                                          const char *file, int32_t line),
                               void *user);

/**
 * @brief Conservative root scan of e's lifted frames: calls mark for every word that may be a reference. Optional:
 * the frame range of rl_j_frame_range covers the common case of a CPU layer that keeps its frames' references in one
 * array per thread; both run when both are set.
 */
typedef void rl_j_root_scanner(rl_j_env *e, void (*mark)(rl_j_ref r));

/** @brief How Java threads are scheduled (rl_j_config.sched). */
enum rl_j_sched {
    /** @brief Take the jobj.sched setting (free unless the user chose deterministic). */
    RL_J_SCHED_SETTING = 0,
    /** @brief Java threads run on host threads. */
    RL_J_SCHED_FREE = 1,
    /**
     * @brief Every Java thread is a fiber of the host thread that called rl_j_init, with a virtual clock, so a run
     * with the same input repeats exactly.
     */
    RL_J_SCHED_DETERMINISTIC = 2,
};

/** @brief Startup configuration. */
typedef struct rl_j_config {
    /** @brief Heap limit in bytes (Runtime.totalMemory); Java ME profiles set 200 KiB to 4 MiB. */
    uint64_t heap_limit;
    /** @brief Where the heap region goes: NULL to reserve it from the host, else a reserved range (Android). */
    void *heap_base;
    const rl_j_thread_backend *backend;
    rl_j_resource_fn *resource;
    void *resource_user;
    rl_j_uncaught_fn *uncaught;
    rl_j_stack_walker *walker;
    rl_j_root_scanner *scanner;
    /** @brief enum rl_j_sched: an explicit mode wins over the jobj.sched setting; 0 takes the setting. */
    uint32_t sched;
    /**
     * @brief With epoch_set, the deterministic clock's start in milliseconds since 1970, winning over the
     * jobj.epoch_ms setting; without it the setting applies.
     */
    bool epoch_set;
    int64_t epoch_ms;
} rl_j_config;

/**
 * @brief A Java thread's state. Lifted code reads exc and poll directly; the rest is jobj's.
 */
struct rl_j_env {
    /** @brief The pending exception, 0 when none. */
    rl_j_ref exc;
    /** @brief Nonzero when the thread must call rl_j_safepoint (collection, deterministic switch, stop). */
    volatile uint32_t poll;
    /** @brief The CPU layer's context for this thread. */
    void *cpu;
    /** @brief The java.lang.Thread object. */
    rl_j_ref thread;
    /** @brief jobj's private part. */
    struct rl_j_thread *priv;
};

/** @brief Starts jobj for program p (once, before any other call); returns 0, or -1 when the heap cannot be had. */
RL_RUNTIME_API int rl_j_init(const rl_j_program *p, const rl_j_config *cfg);
/** @brief The main thread's environment (created by rl_j_init, bound to the calling host thread). */
RL_RUNTIME_API rl_j_env *rl_j_main_env(void);
/** @brief The calling host thread's environment, NULL for a thread jobj does not know. */
RL_RUNTIME_API rl_j_env *rl_j_current(void);

/** @brief Host address of the heap region; an object lives at rl_j_heap_base() + ref. */
RL_RUNTIME_API uint8_t *rl_j_heap_base(void);

/** @brief Host address of the object r (no null check). */
static inline uint8_t *rl_j_obj(rl_j_ref r)
{
    return rl_j_heap_base() + r;
}

/** @brief The program's class table entry id. */
RL_RUNTIME_API const rl_j_class *rl_j_class_at(uint32_t id);

/** @brief The class of a non-null object. */
static inline const rl_j_class *rl_j_class_of(rl_j_ref r)
{
    uint32_t id;
    memcpy(&id, rl_j_obj(r), sizeof id);
    return rl_j_class_at(id);
}

/** @name Exceptions */
/** @{ */
/** @brief Throws exc (NullPointerException when exc is null). */
RL_RUNTIME_API void rl_j_throw(rl_j_env *e, rl_j_ref exc);
/** @brief Creates an exception of cls with message msg (modified UTF-8, may be NULL) and throws it. */
RL_RUNTIME_API void rl_j_throw_new(rl_j_env *e, const rl_j_class *cls, const char *msg);
RL_RUNTIME_API void rl_j_throw_npe(rl_j_env *e);
/** @brief ArithmeticException "/ by zero" (integer division or remainder by zero). */
RL_RUNTIME_API void rl_j_throw_arith(rl_j_env *e);
RL_RUNTIME_API void rl_j_throw_index(rl_j_env *e, int32_t index, int32_t length);
/** @brief The linkage error of kind for the unresolved name the build recorded ("pkg/Cls.name:desc"). */
RL_RUNTIME_API void rl_j_throw_linkage(rl_j_env *e, enum rl_j_linkage kind, const char *name);
/**
 * @brief Whether the pending exception is an instance of cls (a catch clause). Without side effects; it is
 * rl_j_instanceof(e->exc, cls), which a CPU layer may call directly on any reference.
 */
RL_RUNTIME_API bool rl_j_exception_is(rl_j_env *e, const rl_j_class *cls);
/** @brief Takes the pending exception for a handler (move-exception, astore of a caught exception). */
static inline rl_j_ref rl_j_exception_take(rl_j_env *e)
{
    rl_j_ref r = e->exc;
    e->exc = 0;
    return r;
}
/**
 * @brief Throwable.fillInStackTrace (the constructor's native): fills throwable's trace from the stack walker and
 * closes it, so an exception made in one method and thrown in another keeps the frames of where it was made. Without a
 * walker it leaves the trace open and empty, and the throw site starts it.
 */
RL_RUNTIME_API void rl_j_fill_stack_trace(rl_j_env *e, rl_j_ref throwable);
/**
 * @brief Throws exc (NullPointerException when exc is null) from site: athrow and throw, and the inline null, bounds
 * and divide checks lifted code makes itself. A trace is open from the time the exception is created until a handler
 * takes it, and closed after: on an open trace site is appended, on a closed one (a rethrown exception, a finally
 * block's catch-all followed by athrow, an exception filled at construction) nothing changes, so a trace is the one
 * Java fixes.
 */
RL_RUNTIME_API void rl_j_throw_at(rl_j_env *e, rl_j_ref exc, const rl_j_site *site);
/**
 * @brief Adds site to the pending exception's trace when it is open: lifted code calls it on the branch where a call
 * it made returned with an exception pending, before it looks for a handler or returns RL_PENDING; never on the normal
 * path. When the trace is still empty (an exception jobj raised inside the call: a failed checkcast, an
 * ArrayStoreException, OutOfMemoryError from rl_j_new or rl_j_array_new, a class initializer's error) site becomes its
 * first frame, so no throwing function needs a site of its own.
 */
RL_RUNTIME_API void rl_j_unwind_site(rl_j_env *e, const rl_j_site *site);
/**
 * @brief Takes the pending exception for the handler at site (move-exception, a handler's astore). On an open trace
 * it appends site only when the trace is empty or its newest frame is another method: the catching activation has
 * normally recorded itself already, at its throw or call line, through rl_j_throw_at or rl_j_unwind_site, and Java
 * keeps one frame per activation. It then completes the trace from the stack walker with the frames that called
 * site's method (the walker's innermost frame is site's own), closes it, and returns the exception. Use it instead of
 * rl_j_exception_take at every handler entry.
 */
RL_RUNTIME_API rl_j_ref rl_j_catch_site(rl_j_env *e, const rl_j_site *site);
/** @} */

/** @name Classes and objects */
/** @{ */
/** @brief Whether cls has been initialized (the fast check before a static access). */
static inline bool rl_j_class_ready(const rl_j_class *cls)
{
    return __atomic_load_n(&cls->state->init, __ATOMIC_ACQUIRE) == 2;
}
/** @brief Initializes cls and its superclasses (JLS 12.4.2); on failure an exception is pending. */
RL_RUNTIME_API void rl_j_class_init(rl_j_env *e, const rl_j_class *cls);
/** @brief A new zeroed instance of cls, initializing cls first (new, new-instance). */
RL_RUNTIME_API rl_j_ref rl_j_new(rl_j_env *e, const rl_j_class *cls);
/** @brief Whether r is a non-null instance of cls. Without side effects: it allocates nothing and never throws. */
RL_RUNTIME_API bool rl_j_instanceof(rl_j_ref r, const rl_j_class *cls);
/** @brief ClassCastException unless r is null or an instance of cls. */
RL_RUNTIME_API void rl_j_checkcast(rl_j_env *e, rl_j_ref r, const rl_j_class *cls);
/** @brief The code of vtable slot of r's class (NullPointerException when r is null). */
RL_RUNTIME_API rl_j_code rl_j_vcall_target(rl_j_env *e, rl_j_ref r, uint32_t slot);
/** @brief The code of slot of interface iface in r's class (NullPointerException, IncompatibleClassChangeError). */
RL_RUNTIME_API rl_j_code rl_j_icall_target(rl_j_env *e, rl_j_ref r, const rl_j_class *iface, uint32_t slot);
/** @brief The java.lang.Class object of cls. */
RL_RUNTIME_API rl_j_ref rl_j_class_object(rl_j_env *e, const rl_j_class *cls);
/** @brief The class a java.lang.Class object stands for. */
RL_RUNTIME_API const rl_j_class *rl_j_class_from_object(rl_j_ref mirror);
/** @brief Class.forName over the program's table (name with dots or slashes); ClassNotFoundException when absent. */
RL_RUNTIME_API const rl_j_class *rl_j_class_for_name(rl_j_env *e, rl_j_ref name);
/** @brief Class.newInstance: InstantiationException or IllegalAccessException as Java ME and Java SE define them. */
RL_RUNTIME_API rl_j_ref rl_j_new_instance(rl_j_env *e, const rl_j_class *cls);
/** @brief The identity hash of r (Object.hashCode, System.identityHashCode): stable, the heap never moves. */
RL_RUNTIME_API int32_t rl_j_identity_hash(rl_j_ref r);
/** @brief A shallow copy of r (Object.clone; arrays and Cloneable instances). */
RL_RUNTIME_API rl_j_ref rl_j_clone(rl_j_env *e, rl_j_ref r);
/** @} */

/** @name Strings */
/** @{ */
/** @brief The interned String of the program's string constant id (const-string, ldc). */
RL_RUNTIME_API rl_j_ref rl_j_string(rl_j_env *e, uint32_t id);
RL_RUNTIME_API rl_j_ref rl_j_string_utf16(rl_j_env *e, const uint16_t *chars, uint32_t count);
RL_RUNTIME_API rl_j_ref rl_j_string_mutf8(rl_j_env *e, const char *bytes, uint32_t length);
/** @brief String.intern. */
RL_RUNTIME_API rl_j_ref rl_j_string_intern(rl_j_env *e, rl_j_ref s);
/**
 * @brief The UTF-16 units of s when the library's layout keeps them as UTF-16 in place: a pointer into its storage
 * (valid until the next allocation) and the count. Returns NULL with the count set when s holds Latin-1 bytes or
 * the layout keeps no char[]; use rl_j_string_length and rl_j_string_copy then, which work for every layout.
 */
RL_RUNTIME_API const uint16_t *rl_j_string_chars(rl_j_ref s, uint32_t *count);
/** @brief The number of UTF-16 units of s (String.length), for every layout. */
RL_RUNTIME_API uint32_t rl_j_string_length(rl_j_ref s);
/** @brief Unit i of s (String.charAt without the bounds check: the caller checks i against rl_j_string_length). */
RL_RUNTIME_API uint16_t rl_j_string_char_at(rl_j_ref s, uint32_t i);
/**
 * @brief Copies count units of s from unit start into dst (the caller checks the range); for every layout. It never
 * allocates, so it is safe between safepoints and does not move or free s.
 */
RL_RUNTIME_API void rl_j_string_copy(rl_j_ref s, uint32_t start, uint32_t count, uint16_t *dst);
/** @brief Whether s holds only Latin-1 units in compact form (always false for RL_J_STRING_CHARS). */
RL_RUNTIME_API bool rl_j_string_latin1(rl_j_ref s);
/** @brief Writes s as modified UTF-8 with a terminating NUL into buf of size cap; returns the full length. */
RL_RUNTIME_API size_t rl_j_string_mutf8_into(rl_j_ref s, char *buf, size_t cap);
/** @} */

/** @name Arrays */
/** @{ */
/** @brief A new zeroed array of array class cls (NegativeArraySizeException, OutOfMemoryError). */
RL_RUNTIME_API rl_j_ref rl_j_array_new(rl_j_env *e, const rl_j_class *cls, int32_t length);
/** @brief multianewarray / filled-new-array of dims dimensions with the given lengths. */
RL_RUNTIME_API rl_j_ref rl_j_array_new_multi(rl_j_env *e, const rl_j_class *cls, uint32_t dims,
                                             const int32_t *lengths);
/** @brief The length of array a (NullPointerException when a is null). */
static inline int32_t rl_j_array_length(rl_j_env *e, rl_j_ref a)
{
    if (a == 0) {
        rl_j_throw_npe(e);
        return 0;
    }
    int32_t n;
    memcpy(&n, rl_j_obj(a) + RL_J_ARRAY_LENGTH, sizeof n);
    return n;
}
/** @brief Address of element i of a after the null and bounds checks, or NULL with the exception pending. */
static inline uint8_t *rl_j_element(rl_j_env *e, rl_j_ref a, int32_t i, uint32_t size)
{
    int32_t n = rl_j_array_length(e, a);
    if (e->exc != 0)
        return NULL;
    if ((uint32_t)i >= (uint32_t)n) {
        rl_j_throw_index(e, i, n);
        return NULL;
    }
    return rl_j_obj(a) + RL_J_ARRAY_DATA + (uint32_t)i * size;
}
/** @brief aput-object / aastore: also ArrayStoreException when v is not assignable to a's element class. */
RL_RUNTIME_API void rl_j_astore_ref(rl_j_env *e, rl_j_ref a, int32_t i, rl_j_ref v);
/** @brief System.arraycopy with Java's checks; overlapping ranges copy as if through a temporary. */
RL_RUNTIME_API void rl_j_arraycopy(rl_j_env *e, rl_j_ref src, int32_t src_pos, rl_j_ref dst, int32_t dst_pos,
                                   int32_t length);
/** @brief fill-array-data: count elements of size bytes from data into a (bounds and null checked). */
RL_RUNTIME_API void rl_j_array_fill(rl_j_env *e, rl_j_ref a, const void *data, uint32_t size, uint32_t count);
/** @} */

/** @name Monitors */
/** @{ */
RL_RUNTIME_API void rl_j_monitor_enter(rl_j_env *e, rl_j_ref r);
/** @brief IllegalMonitorStateException when the thread does not hold r's monitor. */
RL_RUNTIME_API void rl_j_monitor_exit(rl_j_env *e, rl_j_ref r);
/** @brief Object.wait(ms, ns); ms and ns 0 waits until notified. InterruptedException, IllegalMonitorStateException. */
RL_RUNTIME_API void rl_j_monitor_wait(rl_j_env *e, rl_j_ref r, int64_t ms, int32_t ns);
RL_RUNTIME_API void rl_j_monitor_notify(rl_j_env *e, rl_j_ref r);
RL_RUNTIME_API void rl_j_monitor_notify_all(rl_j_env *e, rl_j_ref r);
/** @} */

/** @name Threads */
/** @{ */
/** @brief Thread.start: IllegalThreadStateException when already started; the new thread runs lib->thread_run. */
RL_RUNTIME_API void rl_j_thread_start(rl_j_env *e, rl_j_ref thread);
RL_RUNTIME_API bool rl_j_thread_alive(rl_j_ref thread);
/** @brief Thread.join(ms); ms 0 waits until the thread ends. InterruptedException. */
RL_RUNTIME_API void rl_j_thread_join(rl_j_env *e, rl_j_ref thread, int64_t ms);
/** @brief Thread.sleep(ms, ns). InterruptedException. */
RL_RUNTIME_API void rl_j_thread_sleep(rl_j_env *e, int64_t ms, int32_t ns);
RL_RUNTIME_API void rl_j_thread_yield(rl_j_env *e);
RL_RUNTIME_API void rl_j_thread_interrupt(rl_j_env *e, rl_j_ref thread);
/** @brief Thread.interrupted (clear true) or isInterrupted (clear false) of the current thread. */
RL_RUNTIME_API bool rl_j_thread_interrupted(rl_j_env *e, bool clear);
RL_RUNTIME_API void rl_j_thread_set_priority(rl_j_env *e, rl_j_ref thread, int32_t priority);
/** @brief Live Java threads (Thread.activeCount). */
RL_RUNTIME_API int32_t rl_j_thread_count(void);
/**
 * @brief Brings e to a safepoint: lets a collection run, switches threads in deterministic mode. Lifted code calls it
 * when e->poll is set, at the emitted preemption checks and before calls that may block.
 */
RL_RUNTIME_API void rl_j_safepoint(rl_j_env *e);
/** @brief Marks e as outside Java code (a native call, a blocking system call): the collector does not wait for it. */
RL_RUNTIME_API void rl_j_leave_java(rl_j_env *e);
/** @brief Returns e to Java code, waiting for a collection in progress. */
RL_RUNTIME_API void rl_j_enter_java(rl_j_env *e);
/**
 * @brief Lets the calling host thread run Java code (JNI AttachCurrentThread): creates a java.lang.Thread named name
 * (modified UTF-8) and an environment that the collector and safepoints count. Returns the existing environment when
 * the thread is attached already; NULL with OutOfMemoryError impossible to report (no heap). In deterministic mode a
 * host thread may not attach: use rl_j_post.
 */
RL_RUNTIME_API rl_j_env *rl_j_attach(const char *name);
/** @brief Ends an attachment made by rl_j_attach: the Thread object ends as a thread that returned from run(). */
RL_RUNTIME_API void rl_j_detach(rl_j_env *e);
/** @brief Work for a Java thread from outside Java code; runs on a Java thread at a safepoint. */
typedef void rl_j_task(rl_j_env *e, void *user);
/**
 * @brief Queues fn(user) to run on the main Java thread's event queue at rl_j_time_ms() >= at_ms (0: as soon as
 * possible), in order of at_ms, then of posting. Safe from any host thread. In deterministic mode this is the only way
 * host input reaches Java code, and it runs at a fixed virtual time, so an input replay repeats exactly.
 */
RL_RUNTIME_API void rl_j_post(rl_j_task *fn, void *user, uint64_t at_ms);
/**
 * @brief Runs the tasks rl_j_post queued whose time has come, on e (the main Java thread's event loop calls it);
 * returns the time of the next queued task, or UINT64_MAX.
 */
RL_RUNTIME_API uint64_t rl_j_run_posted(rl_j_env *e);
/**
 * @brief Stops every Java thread but the caller at its next safepoint (the runtime menu's pause, MIDlet.pauseApp,
 * Activity.onPause when the guest wants it); returns when all are stopped. Threads outside Java code stop when they
 * come back (rl_j_enter_java). Nests: each call needs one rl_j_resume_all.
 */
RL_RUNTIME_API void rl_j_suspend_all(void);
RL_RUNTIME_API void rl_j_resume_all(void);
/**
 * @brief Ends every Java thread but the caller (MIDlet.notifyDestroyed, process exit): each unwinds from its next
 * safepoint or from wait, sleep or join, which wake at once, running no further Java code; returns when all have
 * ended. Monitors they held are released.
 */
RL_RUNTIME_API void rl_j_stop_all(void);
/**
 * @brief The Java clock in milliseconds since the epoch (System.currentTimeMillis, java.util.Timer, timed waits and
 * sleeps): the host's wall clock, or the virtual clock in deterministic mode, which advances only when every Java
 * thread waits and jumps to the earliest deadline.
 */
RL_RUNTIME_API uint64_t rl_j_time_ms(void);
/** @brief The monotonic Java clock in nanoseconds (System.nanoTime), virtual in deterministic mode. */
RL_RUNTIME_API uint64_t rl_j_time_ns(void);
/** @} */

/** @name Heap and collector */
/** @{ */
/** @brief Runtime.gc: a full collection; weak referents that only weak references reach are cleared. */
RL_RUNTIME_API void rl_j_gc(rl_j_env *e);
/** @brief Runtime.freeMemory and totalMemory against the heap limit, exact. */
RL_RUNTIME_API uint64_t rl_j_heap_free(void);
RL_RUNTIME_API uint64_t rl_j_heap_total(void);
/**
 * @brief Counts bytes of host memory a Java object owns (a native image, an audio buffer, a direct ByteBuffer)
 * against the heap limit, so Runtime.freeMemory and totalMemory and OutOfMemoryError see it. When the bytes do not
 * fit it collects once and tries again; returns false with OutOfMemoryError pending when they still do not fit.
 */
RL_RUNTIME_API bool rl_j_heap_reserve(rl_j_env *e, uint64_t bytes);
/** @brief Returns bytes counted by rl_j_heap_reserve (when the host memory is freed). */
RL_RUNTIME_API void rl_j_heap_release(uint64_t bytes);
/**
 * @brief Sets e's frame storage: the live words [lo, *top), where top points at the CPU layer's own pointer to the end
 * of its live frames (its stack top), so slots above the live top (dead frames) are never scanned. The collector scans
 * every aligned 32-bit word in that range conservatively, counting only words that point at the start of an object, as
 * it does for rl_j_root_scanner. A CPU layer calls it when a thread starts and again when the storage moves; lo NULL
 * clears it. *top is read only while e is stopped at a safepoint or outside Java code, and must lie at or above lo.
 */
RL_RUNTIME_API void rl_j_frame_range(rl_j_env *e, const void *lo, const void *const *top);
/** @brief A global root (a JNI global reference, a host cache); returns a handle for rl_j_root_remove. */
RL_RUNTIME_API uint32_t rl_j_root_add(rl_j_ref r);
RL_RUNTIME_API void rl_j_root_remove(uint32_t handle);
/** @} */

/**
 * @brief The bytes of resource name as a new byte[], or 0 when absent (Class.getResourceAsStream's native half). name
 * is absolute, without a leading '/' ("res/img.png"): the Java library resolves a relative name against the class's
 * package and strips the '/' before calling, as Class.getResourceAsStream specifies; jobj passes it to the resource
 * hook unchanged.
 */
RL_RUNTIME_API rl_j_ref rl_j_resource(rl_j_env *e, rl_j_ref name);

#ifdef __cplusplus
}
#endif

#endif