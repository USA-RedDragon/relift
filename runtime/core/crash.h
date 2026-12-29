/**
 * @file crash.h
 * @brief Crash reports: the function maps of the lifted code, the host
 * signal or exception handler, and a report with the faulting guest
 * address, the fiber (guest CPU) that faulted, a guest backtrace and the
 * host backtrace (docs/abi.md section 11).
 *
 * Depends on the C library, the host OS and the fibers only, so a program
 * can link the crash handler without the rest of the core (the crash test
 * does).
 */
#ifndef RELIFT_CRASH_H
#define RELIFT_CRASH_H

#include <relift/abi_core.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** @brief Most host frames a report walks. */
#define RL_CRASH_MAX_FRAMES 64

/**
 * @brief Registers function maps for crash reports. Call before guest code
 * runs (not from a signal handler); maps must outlive the process. Returns 0,
 * or -1 for a map with another version, an unsorted map, or no memory.
 */
RL_RUNTIME_API int rl_fn_maps_register(const rl_fn_map *const *maps, uint32_t count);
RL_RUNTIME_API int rl_fn_maps_register_units(const rl_unit *const *units, uint32_t count);
/** @brief 0 when every map has the current version and its functions in guest address order without overlap, else -1 (what rl_fn_maps_register refuses). */
RL_RUNTIME_API int rl_fn_maps_check(const rl_fn_map *const *maps, uint32_t count);
/** @brief Forgets every registered map (tests). */
RL_RUNTIME_API void rl_fn_maps_reset(void);

typedef struct rl_fn_index rl_fn_index;
rl_fn_index *rl_fn_index_empty(void);
bool rl_fn_writer_begin(void);
void rl_fn_writer_end(void);
int rl_fn_index_stage(rl_fn_index **next, const rl_unit *const *units, uint32_t count);
rl_fn_index *rl_fn_index_exchange(rl_fn_index *next);
void rl_fn_index_release(rl_fn_index *old);

/** @brief A function found in the maps. */
typedef struct rl_fn_hit {
    /** @brief The map holding the function. */
    const rl_fn_map *map;
    /** @brief The function. */
    const rl_fn_info *fn;
    /** @brief Host pc minus the host function start, or guest address minus guest_addr. */
    uint64_t off;
    /** @brief True when the pc lies in the map's lifted-code section, so the match is certain. */
    bool exact;
} rl_fn_hit;

/** @brief Finds the lifted function whose host code holds pc. Safe in a signal handler. */
RL_RUNTIME_API bool rl_fn_find_host(uintptr_t pc, rl_fn_hit *out);
/** @brief Finds the lifted function whose guest range holds a. Safe in a signal handler. */
RL_RUNTIME_API bool rl_fn_find_guest(uint64_t a, rl_fn_hit *out);

/**
 * @brief Whether s matches the glob pat: `*` any run, `?` one character, `[abc]` and `[a-f]` one of a set (`[!..]`
 * or `[^..]` not one of it), anything else itself.
 */
RL_RUNTIME_API bool rl_fn_glob(const char *pat, const char *s);
/**
 * @brief Whether function f of map m matches one of the comma separated globs in pats. A glob is tried against the
 * host symbol, the readable guest name, `module+0x<offset>` (the function's entry minus the module's load address, in
 * lowercase hex without padding) and `fn_<8 hex digits>` of that offset, so a stripped game's functions can be named
 * by address.
 */
RL_RUNTIME_API bool rl_fn_matches(const rl_fn_map *m, const rl_fn_info *f, const char *pats);
/** @brief Matches a literal nonempty item of a comma-separated list. */
bool rl_option_list_contains(const char *list, const char *item);
/** @brief Calls cb for every function of every registered map, in registration order. */
RL_RUNTIME_API void rl_fn_maps_each(void (*cb)(const rl_fn_map *m, const rl_fn_info *f, void *arg), void *arg);

/**
 * @brief Tells reports where guest memory is: base is guest address 0, and
 * [lo, lo + len) is the host reservation including its guards.
 */
RL_RUNTIME_API void rl_crash_set_space(const uint8_t *base, uintptr_t lo, uint64_t len);

/** @brief Writes extra report lines (the CPU layer's register summary of the current thread) into buf. */
typedef void rl_crash_extra(char *buf, size_t n);
/** @brief Sets the extra-lines hook (NULL for none). */
RL_RUNTIME_API void rl_crash_set_extra(rl_crash_extra *fn);

/** @brief What a report is about. */
typedef struct rl_crash_info {
    /** @brief Kind for the first line, such as "SIGSEGV" or "EXCEPTION_ACCESS_VIOLATION". */
    const char *kind;
    /** @brief Host fault address, 0 when the kind has none. */
    uintptr_t addr;
    /** @brief True when addr is meaningful. */
    bool has_addr;
    /** @brief Host pc of the faulting instruction. */
    uintptr_t pc;
    /** @brief Host sp at the fault, which tells the fiber (guest CPU) that faulted; 0 when unknown. */
    uintptr_t sp;
    /** @brief True when the host reported a stack overflow (Windows); a fault in a fiber's guard also counts. */
    bool stack_overflow;
    /** @brief Host frames, innermost first: frames[0] is pc. */
    uintptr_t frames[RL_CRASH_MAX_FRAMES];
    /** @brief Number of frames. */
    int nframes;
    /** @brief The faulting thread's name, empty when unknown. */
    char thread[16];
} rl_crash_info;

RL_RUNTIME_API void rl_crash_report(const rl_crash_info *ci);
/** @brief Formats the report into buf (NUL terminated); returns the length. */
RL_RUNTIME_API size_t rl_crash_format(const rl_crash_info *ci, char *buf, size_t n);

/**
 * @brief Installs the crash handler: SIGSEGV, SIGBUS and SIGILL on POSIX
 * hosts (the core's fault handler takes SIGSEGV and SIGBUS over and calls
 * rl_crash_signal when it cannot resolve a fault), a vectored exception
 * handler on Windows. Idempotent.
 */
RL_RUNTIME_API void rl_crash_install(void);

/**
 * @brief POSIX: reports signal sig with its siginfo and ucontext (as void
 * pointers). The caller then restores the default action so the signal ends
 * the process.
 */
RL_RUNTIME_API void rl_crash_signal(int sig, void *siginfo, void *ucontext);
/** @brief rl_crash_signal with the report's kind given (a stop the runtime chose, not a host signal's name). */
RL_RUNTIME_API void rl_crash_signal_kind(int sig, void *siginfo, void *ucontext, const char *kind);

/** @brief Writes "module+0xoff" or "symbol+0xoff [module]" for a host pc into buf; false when nothing is known. Host-OS part. */
RL_RUNTIME_API bool rl_crash_os_symbolize(uintptr_t pc, char *buf, size_t n);
/** @brief The executable build ID and load bias, if available. Safe to query after a signal. */
bool rl_crash_os_program_id(char *buf, size_t n, uintptr_t *base);
/**
 * @brief pc as an offset into the host module (executable or library) that holds it, or pc itself when none is known;
 * with sym, the nearest exported symbol before pc and pc's offset from it where the host OS knows them (NULL and 0
 * otherwise). For logs that name code sites so they can be found in the binary. Host-OS part.
 */
RL_RUNTIME_API uintptr_t rl_crash_os_module_offset(const void *pc, const char **sym, uintptr_t *sym_off);
/** @brief Writes n bytes to stderr. Host-OS part. */
void rl_crash_os_write(const char *s, size_t n);
/**
 * @brief Fills frames with the return addresses of the calling thread's host
 * frames, innermost first, starting with the caller of this function; returns
 * the count. Frame-pointer walk on POSIX hosts, the unwind tables on
 * Windows. Host-OS part.
 */
RL_RUNTIME_API int rl_crash_capture(uintptr_t *frames, int max);
/**
 * @brief POSIX hosts: fills frames with the host pc of the interrupted code in ucontext (a signal handler's third
 * argument) and the return addresses of its frame-pointer chain, innermost first; returns the count (0 when the
 * context has no pc). Safe in a signal handler.
 */
RL_RUNTIME_API int rl_crash_walk_context(void *ucontext, uintptr_t *frames, int max);
#if !defined(_WIN32) && !defined(__wasi__)
void rl_crash_set_thread_capture(void *(*fn)(void));
void *rl_crash_report_thread(void);
#endif

typedef void rl_crash_file_fn(const char *text, size_t len);
/** @brief Sets the crash report's file writer (the stop reports' rl_report_prepare sets one), or NULL for none. */
RL_RUNTIME_API void rl_crash_set_file(rl_crash_file_fn *fn);

#endif