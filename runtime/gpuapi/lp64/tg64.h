/**
 * @file tg64.h
 * @brief The 64-bit core of the GPU-API forwarding for x86-64 and AArch64
 * Linux guests (the generated OpenGL and EGL thunks of relift-vkgen and the
 * hand-written ones): per-call state, guest memory access, strings, buffer
 * offsets and host library binding.
 *
 * Guest and host share the LP64 data model, so a thunk converts nothing:
 * it reads its arguments from the guest registers and stack, calls the host
 * library with them (data pointers point into the guest window in place)
 * and sets the return register. The register file belongs to the CPU layer,
 * which reaches the thunks through the tg64_arch_* functions below
 * (arch_x64.c, arch_a64.c).
 */
#ifndef RELIFT_TG64_H
#define RELIFT_TG64_H

#include <relift/abi_core.h>

#include <stddef.h>
#include <stdint.h>
#include <string.h>

/** @brief The argument registers of one call, as raw 64-bit values, and where its stack arguments start. */
typedef struct tg64_args {
    /** @brief The integer argument registers (rdi, rsi, rdx, rcx, r8, r9 or x0 to x7). */
    uint64_t ai[8];
    /** @brief The low 64 bits of the vector argument registers (xmm0 to xmm7 or v0 to v7). */
    uint64_t af[8];
    /** @brief Guest address of the first stack argument. */
    uint64_t stack;
} tg64_args;

/** @brief Reads the arguments of the call a thunk was entered by. */
void tg64_arch_args(const rl_ctx *c, uint8_t *mem, tg64_args *a);
/** @brief Sets the integer return register. */
void tg64_arch_ret(rl_ctx *c, uint64_t v);
/** @brief Returns from the thunk the way the guest's `ret` does: pops the return address on x86-64 and gives the guest address the call returns to. */
uint64_t tg64_arch_return(rl_ctx *c, uint8_t *mem);

/** @brief Allocates n zeroed bytes of guest memory, 16-aligned; 0 when out of memory (the guest layer gives it). */
uint64_t tg64_guest_alloc(size_t n);
/** @brief Frees what tg64_guest_alloc gave (n is the size asked for). */
void tg64_guest_free(uint64_t g, size_t n);
/** @brief A guest address whose call runs thunk fn (the guest layer registers it with its dispatch). */
uint64_t tg64_guest_slot(rl_fn fn);
/** @brief The Linux errno of host errno e (the guest layer translates; the identity on a Linux host). */
int tg64_guest_errno(int e);
/** @brief The host descriptor behind guest descriptor fd, or -1 (the guest layer's descriptor table gives it). */
int tg64_host_fd(int fd);
/** @brief Gives host descriptor host (now the guest's) a guest descriptor: the descriptor, or -1 (host closed). */
int tg64_guest_fd(int host);
/** @brief The guest address of symbol name of the guest's library soname: the thunk slot for a wrapped library; 0 when there is none (the guest layer gives it). */
uint64_t tg64_guest_symbol(const char *soname, const char *name);

/**
 * @brief Opens relift's window for a guest window surface of *w by *h pixels (the guest's own window size); when the
 * size is not known (0), gives RELIFT_GL_SIZE (WIDTHxHEIGHT, default 640x480). The window is NULL when the run is
 * headless.
 */
void *tg64_present_open(uint32_t *w, uint32_t *h);
/** @brief Shows a frame of w by h RGBA pixels, bottom row first (as glReadPixels gives it), in the window tg64_present_open gave. */
void tg64_present(void *window, const uint8_t *rgba, uint32_t w, uint32_t h);
/** @brief Closes the window (NULL is fine). */
void tg64_present_close(void *window);

/** @brief Host bytes a call converts into before the arena spills to the heap. */
#define TG64_ARENA 4096

/** @brief The state of one thunk call. */
typedef struct tg64_call {
    /** @brief The guest context. */
    rl_ctx *c;
    /** @brief Guest memory base. */
    uint8_t *mem;
    /** @brief The call's arguments. */
    tg64_args a;
    /** @brief Bytes of the arena in use. */
    size_t used;
    /** @brief Heap blocks this call allocated beyond the arena. */
    void *spill[16];
    /** @brief Number of spill blocks. */
    unsigned nspill;
    /** @brief The call this one runs inside of on the same thread. */
    struct tg64_call *prev;
    /** @brief The host errno when the call began, given back when it ends. */
    int host_errno;
    /** @brief Converted values for this call. */
    _Alignas(16) uint8_t arena[TG64_ARENA];
} tg64_call;

/** @brief A wrapped function: its name and its thunk. */
typedef struct tg64_fn {
    /** @brief The symbol name. */
    const char *name;
    /** @brief The thunk. */
    rl_fn thunk;
} tg64_fn;

/** @brief A forwarded GPU-API library: the soname the guest links and its functions. */
typedef struct tg64_lib {
    /** @brief The soname. */
    const char *soname;
    /** @brief Number of functions. */
    uint32_t count;
    /** @brief The functions, sorted by name. */
    const tg64_fn *fns;
    /** @brief Number of lifted functions (always 0: a forwarded library is wrapped whole). */
    uint32_t lifted_count;
    /** @brief The lifted function names (NULL). */
    const char *const *lifted;
    /** @brief Number of exported variables (always 0). */
    uint32_t data_count;
    /** @brief The exported variables (NULL). */
    void *data;
    /** @brief Loads the host library and binds its functions; the guest layer calls it once before the guest runs. */
    void (*bind)(void);
} tg64_lib;

/**
 * @brief Calls the guest function fn with n integer arguments (n <= 8; on x86-64 those past six go on the stack) on the guest thread of call k, as a call
 * instruction would, and gives its integer result. Every guest register is as before when it returns. The guest
 * layer's rl_call_guest runs it; a guest that unwinds past it or ends its thread is recorded and the call gives 0.
 */
uint64_t tg64_guest_call(struct tg64_call *k, uint64_t fn, const uint64_t *args, unsigned n);
/** @brief The innermost thunk call of this thread, or NULL on a thread that is in no thunk (a driver's own thread). */
struct tg64_call *tg64_current(void);
/**
 * @brief Sets the function every thunk call runs as it ends, on the guest's thread with the call still current: work
 * a driver thread queued for the guest (debug messages) is delivered there. NULL for none.
 */
void tg64_set_drain(void (*drain)(struct tg64_call *k));

/** @brief Starts a call: reads the arguments. */
void tg64_begin(tg64_call *k, rl_ctx *c, uint8_t *mem);
/** @brief Ends a call: frees its spill and returns through the CPU layer. */
uint64_t tg64_end(tg64_call *k);
/** @brief Sets the integer return register of the call's guest. */
static inline void tg64_set_ret(rl_ctx *c, uint64_t v) { tg64_arch_ret(c, v); }
/** @brief n zeroed bytes, 16-aligned, that live until the call ends. */
void *tg64_alloc(tg64_call *k, size_t n);
/** @brief Stops the program: a conversion the thunk cannot make exactly. */
_Noreturn void tg64_fail(const char *fn, const char *what);

/** @brief The n-th integer argument register. */
static inline uint64_t tg64_ai(const tg64_call *k, unsigned n) { return k->a.ai[n]; }
/** @brief The n-th vector argument register, its low 64 bits (a float is in the low 32). */
static inline uint64_t tg64_af(const tg64_call *k, unsigned n) { return k->a.af[n]; }
/** @brief The n-th 8-byte stack argument. */
static inline uint64_t tg64_as(const tg64_call *k, unsigned n)
{
    uint64_t v;
    memcpy(&v, k->mem + k->a.stack + 8u * n, 8);
    return v;
}

/** @brief An element count from a 32-bit signed argument: a negative count is 0 (the host call reports the error). */
static inline uint32_t tg_count(uint32_t v) { return (int32_t)v < 0 ? 0 : v; }

/** @brief Reads a little-endian unsigned integer of n (1, 2, 4 or 8) bytes at host address p. */
static inline uint64_t tg_ld(const uint8_t *p, unsigned n)
{
    uint64_t v = 0;
    memcpy(&v, p, n);
    return v;
}

/** @brief Writes the low n bytes of v at host address p. */
static inline void tg_st(uint8_t *p, unsigned n, uint64_t v) { memcpy(p, &v, n); }

/** @brief A guest pointer as a host pointer into the guest window; 0 is NULL. */
static inline void *tg64_ptr(const tg64_call *k, uint64_t g) { return g ? k->mem + g : NULL; }

/** @brief A host string as a guest pointer: in the window, its guest address; else a guest copy kept per host address and copied again on every return. */
uint64_t tg64_str_out(tg64_call *k, const char *h);
/** @brief The host function name in library soname, or, when the library does not export it, what its lookup function (such as glXGetProcAddressARB; NULL for none) gives; NULL when missing. */
void *tg64_dlsym(const char *soname, const char *name, const char *lookup);

#endif
