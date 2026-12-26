/**
 * @file relift/jvm/abi.h
 * @brief Runtime ABI contract between relift-emitted C for Java ME class files (guests/java/guest) and the JVM CPU
 * layer: the context, the frame stack, calls between lifted methods, the program image and the entries lifted code
 * calls. The object model is runtime/cpus/jobj (relift/jobj.h).
 *
 * Every method, lifted or native, is a function with the lifted signature. Its frame is `slots` 32-bit words at
 * c->fp: the locals first (the arguments, the receiver first, a long or double as two words with the low half
 * first), then the operand stack. A call writes the arguments to the frame `slots` words above the caller's, sets
 * c->fp to it, calls, and sets c->fp back. A result comes back in c->res (32-bit values zero-extended, long and double
 * as their 64 bits). A method that throws returns with the exception pending in e->exc; the caller tests it after
 * the call and goes to its handler or returns in turn, so the host stack unwinds by plain returns.
 *
 * mem is the heap region (rl_j_heap_base()): a reference is an offset into it, as are the field and element addresses
 * lifted loads and stores use. Static fields are in rl_jvm_statics, which lifted code reaches as an offset from mem.
 */
#ifndef RELIFT_JVM_ABI_H
#define RELIFT_JVM_ABI_H

#include <relift/abi_core.h>
#include <relift/jobj.h>
#include <relift/memory_le.h>

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/** @brief Version of this header's contract; any change to a type, layout, signature or constant bumps it. */
#define RL_JVM_ABI_VERSION 3u

/** @brief A Java thread's CPU context. */
struct rl_ctx {
    /** @brief The current method's frame. */
    uint32_t *fp;
    /** @brief The end of the frame stack: a call whose frame would pass it throws StackOverflowError. */
    uint32_t *fp_hi;
    /** @brief The start of the frame stack. */
    uint32_t *fp_lo;
    /** @brief The thread's jobj environment. */
    rl_j_env *env;
    /** @brief The result of the last call. */
    uint64_t res;
    /** @brief Target of a computed transfer the emitter could not place (never taken by Java code). */
    uint64_t pc;
    /** @brief Pending record (the core's block). */
    rl_pending pend;
    RL_PTR(struct rl_thread *, thread);
    RL_PTR(rl_fn *, disp_table);
    uint64_t disp_lo;
    uint64_t disp_count;
};

/** @brief The program a build made (guests/java/guest, program.c). */
typedef struct rl_jvm_image {
    const rl_j_program *prog;
    uint32_t statics_size;
    /** @brief Static slots that start as a string constant: offset in rl_jvm_statics, string id. */
    const uint32_t (*static_strings)[2];
    uint32_t static_string_count;
    /** @brief Offsets of every reference static, the collector's roots. */
    const uint32_t *static_roots;
    uint32_t static_root_count;
    /** @brief The class whose main(String[]) runs, and that method. */
    const rl_j_class *main_class;
    rl_fn main;
    /** @brief Words of every frame. */
    uint32_t slots;
} rl_jvm_image;

/** @name Floating point as Java defines it: IEEE round to nearest even; float-to-integer truncates, saturates and
 * gives 0 for NaN. Values travel as their bits. */
/** @{ */
static inline float rl_jvm_f(uint64_t b)
{
    uint32_t u = (uint32_t)b;
    float f;
    memcpy(&f, &u, sizeof f);
    return f;
}
static inline uint32_t rl_jvm_fb(float f)
{
    uint32_t u;
    memcpy(&u, &f, sizeof u);
    return u;
}
static inline double rl_jvm_d(uint64_t b)
{
    double d;
    memcpy(&d, &b, sizeof d);
    return d;
}
static inline uint64_t rl_jvm_db(double d)
{
    uint64_t u;
    memcpy(&u, &d, sizeof u);
    return u;
}
static inline uint32_t rl_jvm_f32_add(uint64_t a, uint64_t b) { return rl_jvm_fb(rl_jvm_f(a) + rl_jvm_f(b)); }
static inline uint32_t rl_jvm_f32_sub(uint64_t a, uint64_t b) { return rl_jvm_fb(rl_jvm_f(a) - rl_jvm_f(b)); }
static inline uint32_t rl_jvm_f32_mul(uint64_t a, uint64_t b) { return rl_jvm_fb(rl_jvm_f(a) * rl_jvm_f(b)); }
static inline uint32_t rl_jvm_f32_div(uint64_t a, uint64_t b) { return rl_jvm_fb(rl_jvm_f(a) / rl_jvm_f(b)); }
static inline uint64_t rl_jvm_f64_add(uint64_t a, uint64_t b) { return rl_jvm_db(rl_jvm_d(a) + rl_jvm_d(b)); }
static inline uint64_t rl_jvm_f64_sub(uint64_t a, uint64_t b) { return rl_jvm_db(rl_jvm_d(a) - rl_jvm_d(b)); }
static inline uint64_t rl_jvm_f64_mul(uint64_t a, uint64_t b) { return rl_jvm_db(rl_jvm_d(a) * rl_jvm_d(b)); }
static inline uint64_t rl_jvm_f64_div(uint64_t a, uint64_t b) { return rl_jvm_db(rl_jvm_d(a) / rl_jvm_d(b)); }
static inline uint64_t rl_jvm_f32_f64(uint64_t a) { return rl_jvm_db((double)rl_jvm_f(a)); }
static inline uint32_t rl_jvm_f64_f32(uint64_t a) { return rl_jvm_fb((float)rl_jvm_d(a)); }
static inline uint32_t rl_jvm_s32_f32(uint64_t a) { return rl_jvm_fb((float)(int32_t)a); }
static inline uint64_t rl_jvm_s32_f64(uint64_t a) { return rl_jvm_db((double)(int32_t)a); }
static inline uint32_t rl_jvm_s64_f32(uint64_t a) { return rl_jvm_fb((float)(int64_t)a); }
static inline uint64_t rl_jvm_s64_f64(uint64_t a) { return rl_jvm_db((double)(int64_t)a); }
static inline uint32_t rl_jvm_sat32(double x)
{
    if (x != x)
        return 0;
    if (x <= -2147483648.0)
        return 0x80000000u;
    if (x >= 2147483647.0)
        return 0x7fffffffu;
    return (uint32_t)(int32_t)x;
}
static inline uint64_t rl_jvm_sat64(double x)
{
    if (x != x)
        return 0;
    if (x <= -9223372036854775808.0)
        return UINT64_C(0x8000000000000000);
    if (x >= 9223372036854775808.0)
        return UINT64_C(0x7fffffffffffffff);
    return (uint64_t)(int64_t)x;
}
static inline uint32_t rl_jvm_f32_s32(uint64_t a) { return rl_jvm_sat32(rl_jvm_f(a)); }
static inline uint32_t rl_jvm_f64_s32(uint64_t a) { return rl_jvm_sat32(rl_jvm_d(a)); }
static inline uint64_t rl_jvm_f32_s64(uint64_t a) { return rl_jvm_sat64(rl_jvm_f(a)); }
static inline uint64_t rl_jvm_f64_s64(uint64_t a) { return rl_jvm_sat64(rl_jvm_d(a)); }
/** @} */

/** @brief The statics of every class of the program, defined by the program. */
extern uint8_t rl_jvm_statics[];
/** @brief The program's class table, which lifted code indexes by class id. */
extern const rl_j_class *const rl_j_classes[];
/** @brief The names of the references the build could not resolve (rl_j_throw_linkage). */
extern const char *const rl_j_link_names[];

/** @brief Throws StackOverflowError: the frame stack is full. */
RL_RUNTIME_API void rl_jvm_overflow(rl_j_env *e);

/** @brief Calls method fn from host code on e's thread with n argument words; the result is in the context's res. */
RL_RUNTIME_API uint64_t rl_jvm_invoke(rl_j_env *e, rl_fn fn, const uint32_t *args, uint32_t n);

/**
 * @brief The body of a started java.lang.Thread (rl_j_library.thread_run): gives the thread a frame stack and calls the
 * code of vtable slot run_slot (Thread.run) of thread.
 */
RL_RUNTIME_API void rl_jvm_thread_body(rl_j_env *e, rl_j_ref thread, uint32_t run_slot);

/**
 * @brief The application's properties as name, value pairs ending in NULL (a MIDlet suite's merged JAD and manifest
 * attributes), which MIDlet.getAppProperty reads; NULL when the program has none. Set before rl_jvm_main.
 */
extern RL_RUNTIME_API const char *const *rl_jvm_properties;

/** @brief The check lifted code makes at loop back edges and method entries: a safepoint when jobj asked for one. */
static inline void rl_jvm_poll(rl_j_env *e)
{
    if (RL_UNLIKELY(__atomic_load_n(&e->poll, __ATOMIC_RELAXED)))
        rl_j_safepoint(e);
}

/**
 * @brief Runs a program: starts jobj with heap_limit bytes, initializes the main class and calls main with argv as
 * its String[], then waits for every thread it started to end, as a Java VM exits only after its last thread.
 * `--relift-set key=value` arguments (such as jobj.sched=deterministic) are settings, not arguments of main. Returns the
 * process status: 0, 1 after an uncaught exception in main, or System.exit's status.
 */
RL_RUNTIME_API int rl_jvm_main(const rl_jvm_image *img, uint64_t heap_limit, int argc, char **argv);

/** @brief The program's dispatch misses: Java code makes no computed transfer outside its method. */
RL_RUNTIME_API uint64_t rl_dispatch_jump_miss(rl_ctx *c, uint8_t *mem);
RL_RUNTIME_API int rl_undefined(rl_ctx *c, uint8_t *mem, uint64_t pc, uint32_t insn);
RL_RUNTIME_API int rl_trap(rl_ctx *c, uint8_t *mem, uint32_t code);

/** @brief The lookup of RL_JUMP: Java code has no dispatch table, so every lookup misses. */
static inline rl_fn rl_jump_find(rl_ctx *c, uint64_t target)
{
    c->pc = target;
    return NULL;
}

/** @brief Indirect call through the dispatch table: always the miss path. */
static inline rl_fn rl_indirect(rl_ctx *c, uint64_t target)
{
    c->pc = target;
    return rl_dispatch_jump_miss;
}

#endif
