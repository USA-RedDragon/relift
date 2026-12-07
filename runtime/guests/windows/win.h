/**
 * @file win.h
 * @brief The Windows guest layer (.work/design/windows-guest.md): the
 * runtime DLL (relift_win.dll) every lifted image of a program imports, and
 * what relift generates per image (rl_win_desc in its module.c, the reverse
 * stubs in its stubs.S).
 *
 * Each of the program's own PE images is a host image of the same layout
 * holding its lifted code and its reverse stubs. A stub enters rl_win_rev
 * with the guest function in rax and its image's description in r11; the
 * first entry from an image registers it (its units, stubs and import
 * slots), the first entry on a thread gives the thread its context and side
 * stack. Every call from lifted code into system code goes through
 * rl_win_fwd (thunk_x64.S).
 */
#ifndef RELIFT_WIN_H
#define RELIFT_WIN_H

#include "core.h"
#include "x64.h"

#include <stdint.h>

/** @brief rl_win_desc.magic. */
#define RL_WIN_DESC_MAGIC 0x44574C52u

/** @brief The DOS header offset of the description's RVA in a lifted image (two reserved words). */
#define RL_WIN_DESC_RVA_AT 0x28u

/** @brief A guest function's reverse stub. */
typedef struct rl_win_stub {
    /** @brief The guest function. */
    uint64_t guest;
    /** @brief The stub the system calls. */
    const void *stub;
} rl_win_stub;

/** @brief One slot of an image's import address table. */
typedef struct rl_win_import {
    /** @brief The slot's address. */
    uint64_t iat;
    /** @brief The imported function's name, or NULL for an import by ordinal. */
    const char *name;
} rl_win_import;

/** @brief One lifted image (module.c). The first two fields are read by thunk_x64.S. */
typedef struct rl_win_desc {
    /** @brief RL_WIN_DESC_MAGIC. */
    uint32_t magic;
    /** @brief Nonzero once the runtime registered the image. */
    uint32_t registered;
    /** @brief The image's file name. */
    const char *name;
    /** @brief The image's base (its preferred base, where it is loaded). */
    uint64_t base;
    /** @brief The size of its guest part. */
    uint64_t size;
    /** @brief The lowest and highest guest address of every image of the program. */
    uint64_t program_lo, program_hi;
    /** @brief The image set's identity. */
    const uint8_t *image_id;
    /** @brief The image's lifted units. */
    const rl_unit *const *units;
    /** @brief How many. */
    uint32_t unit_count;
    /** @brief Its reverse stubs, sorted by guest address. */
    const rl_win_stub *stubs;
    /** @brief How many. */
    uint32_t stub_count;
    /** @brief Its import address table slots. */
    const rl_win_import *imports;
    /** @brief How many. */
    uint32_t import_count;
} rl_win_desc;

/** @brief Kinds of rl_win_cb: where a function takes a guest function the system will call. */
enum rl_win_cb_kind {
    /** @brief Argument arg is the function. */
    RL_WIN_CB_ARG = 1,
    /** @brief Argument arg points at a structure with the function at offset. */
    RL_WIN_CB_FIELD = 2,
    /** @brief Arguments arg and arg2 are the first and the end of an array of functions. */
    RL_WIN_CB_ARRAY = 3,
    /** @brief Argument arg is the function when argument arg2, an int, equals value. */
    RL_WIN_CB_ARG_IF = 4,
};

/** @brief One callback position of a system function. */
typedef struct rl_win_cb {
    /** @brief enum rl_win_cb_kind. */
    uint8_t kind;
    /** @brief The argument (0-based). */
    uint8_t arg;
    /** @brief The second argument of RL_WIN_CB_ARRAY and RL_WIN_CB_ARG_IF. */
    uint8_t arg2;
    /** @brief Reserved, zero. */
    uint8_t reserved;
    /** @brief The structure offset of RL_WIN_CB_FIELD. */
    uint32_t offset;
    /** @brief The value of RL_WIN_CB_ARG_IF. */
    int64_t value;
} rl_win_cb;

/** @brief What the runtime does around a system function besides the call. */
enum rl_win_role {
    /** @brief Nothing. */
    RL_WIN_ROLE_NONE = 0,
    /** @brief RtlUnwindEx or RtlUnwind: the target lands in rl_win_land. */
    RL_WIN_ROLE_UNWIND = 1,
    /** @brief RtlCaptureContext: the guest's registers, not the thunk's. */
    RL_WIN_ROLE_CAPTURE = 2,
    /** @brief GetProcAddress: the address it gives is remembered with its name. */
    RL_WIN_ROLE_GETPROC = 3,
    /** @brief AddVectoredExceptionHandler: a guest handler added first goes behind the runtime's safety net. */
    RL_WIN_ROLE_VEH = 4,
    /** @brief VirtualAlloc: a committed executable range is run-time code (code.c). */
    RL_WIN_ROLE_VALLOC = 5,
    /** @brief VirtualProtect: a range becomes run-time code or stops being it. */
    RL_WIN_ROLE_VPROTECT = 6,
    /** @brief VirtualFree: a range stops being run-time code. */
    RL_WIN_ROLE_VFREE = 7,
};

/** @brief A system function the runtime knows: its callbacks and its role. */
typedef struct rl_win_func {
    /** @brief The function's name. */
    const char *name;
    /** @brief Its first entry in rl_win_cbs. */
    uint16_t cb_first;
    /** @brief Its number of entries there. */
    uint16_t cb_count;
    /** @brief enum rl_win_role. */
    uint16_t role;
    /** @brief Reserved, zero. */
    uint16_t reserved;
} rl_win_func;

/** @brief The system functions the runtime knows, sorted by name (callbacks.c, generated). */
extern const rl_win_func rl_win_funcs[];
/** @brief How many. */
extern const uint32_t rl_win_func_count;
/** @brief Their callback positions. */
extern const rl_win_cb rl_win_cbs[];

/** @brief The registers rl_win_save keeps (thunk_x64.S). */
typedef struct rl_win_jmp {
    /** @brief rbx rbp rdi rsi r12-r15, the stack pointer and the return address, then xmm6-xmm15. */
    uint64_t w[30];
} rl_win_jmp;

/** @brief Saves the caller's callee-saved state in j: 0 now, 1 when rl_win_resume(j) comes back here. */
__attribute__((returns_twice)) int rl_win_save(rl_win_jmp *j);
/** @brief Returns 1 from the rl_win_save that filled j; its frame must still be live. */
_Noreturn void rl_win_resume(rl_win_jmp *j);

/** @brief One host entry of guest code on a thread (rl_win_rev, the start). */
typedef struct win_entry {
    /** @brief Where an unwind resumes the entry's dispatch loop. */
    rl_win_jmp jb;
    /** @brief The guest stack pointer at entry (the return address's slot). */
    uint64_t real_rsp;
    /** @brief The side stack top the entry started from. */
    uint64_t side_top;
    /** @brief The guest address to resume at after an unwind. */
    uint64_t resume;
    /** @brief The enclosing entry. */
    struct win_entry *prev;
} win_entry;

/** @brief Per-thread state; the first two fields are read by thunk_x64.S. */
typedef struct win_thread {
    /** @brief The thread's context. */
    rl_ctx *c;
    /** @brief Where the next switch to the side stack starts. */
    uint64_t side_top;
    /** @brief The guest address an unwind in flight lands at. */
    uint64_t land_pc;
    /** @brief The innermost entry. */
    win_entry *entries;
    /** @brief The side stack. */
    uint8_t *side;
    /** @brief Its size. */
    uint64_t side_size;
    /** @brief The core's thread object. */
    struct rl_thread *rt;
} win_thread;

/** @brief The TLS index of the thread object (below 64; UINT32_MAX before start). */
extern uint32_t rl_win_tls_index;

/** @brief A call from lifted code into system code (thunk_x64.S). */
void rl_win_fwd(rl_ctx *c, uint64_t target, win_thread *w);
/** @brief The reverse entry every stub jumps to, with the guest function in rax and the image's rl_win_desc in r11 (thunk_x64.S). */
RL_RUNTIME_API void rl_win_rev(void);
/** @brief Where unwinds the guest asked for land (thunk_x64.S). */
void rl_win_land(void);
/** @brief Where an image's landing stub sends an `__except` target the system's unwind jumped to, with the target in r10 (thunk_x64.S). */
RL_RUNTIME_API void rl_win_land_to(void);
/** @brief The spare stubs (thunk_x64.S), RL_WIN_SLAB of them, RL_WIN_SLAB_BYTES apart. */
extern const char rl_win_slab_stubs[];
/** @brief The guest functions the spare stubs enter. */
extern uint64_t rl_win_slab_targets[];
/** @brief How many spare stubs there are. */
#define RL_WIN_SLAB 1024u
/** @brief The bytes of one spare stub. */
#define RL_WIN_SLAB_BYTES 32u
/** @brief The bytes between an image's reverse stubs (guests/windows/guest/src/table.rs STUB_BYTES). */
#define RL_WIN_STUB_BYTES 32u

/** @brief Called by rl_win_rev when the thread has no thread object or the image desc is not registered. */
win_thread *rl_win_attach(rl_win_desc *desc);
/** @brief Runs guest function fn on the side stack with the context rl_win_rev filled; returns the context. */
rl_ctx *rl_win_rev_run(win_thread *w, uint64_t fn);
/** @brief Resumes the guest at w->land_pc after an unwind, with the registers rl_win_land stored. */
_Noreturn void rl_win_land_c(win_thread *w);

/** @brief The miss hook: calls into system code, and images not registered yet. */
/**
 * @brief The guest's last error (the TEB's LastErrorValue) is the guest's: runtime work between guest instructions
 * must leave it as guest or system code set it. Every entry from guest or system code into the runtime takes it with
 * rl_win_err_take() first and gives it back with rl_win_err_give() just before control goes on to guest code or to a
 * forwarded system function; in between, the runtime's own Win32 calls (TlsGetValue, VirtualQuery, locks, the log)
 * may change it freely. The entries: rl_win_miss, call_host and getproc_host (calls.c), the safety net, and
 * rl_win_attach (a callback's first entry on a thread), rl_win_rev_run (every callback).
 */
uint32_t rl_win_err_take(void);
/** @brief Gives back the last error rl_win_err_take took. */
void rl_win_err_give(uint32_t e);
rl_fn rl_win_miss(rl_ctx *c, uint64_t target);

/* Run-time code regions (code.c). */
/** @brief Dispatch misses into run-time code (RELIFT_STATS). */
extern uint64_t rl_win_stat_rtcode;
/** @brief The allocation base of the region holding a, or 0. */
uint64_t rl_win_code_alloc_of(uint64_t a);
/**
 * @brief After a call to a function of role VALLOC, VPROTECT or VFREE: args are its first four arguments (rcx, rdx,
 * r8, r9 at the call), result its rax, alloc for VFREE the allocation base of its address read before the call.
 */
void rl_win_code_note(uint16_t role, const uint64_t args[4], uint64_t result, uint64_t alloc);
/** @brief Whether a lies in a range the guest made executable and holds so (run-time code). */
int rl_win_code_has(uint64_t a);
/** @brief Pages of run-time code held now (RELIFT_STATS). */
uint64_t rl_win_code_pages(void);
/** @brief The guest function of reverse stub a (an image's own or a spare one), or 0 when a is no stub. */
uint64_t rl_win_stub_guest(uint64_t a);
/** @brief The guest address of the landing stub at a (an `__except` target), or 0 when a is none. */
uint64_t rl_win_land_guest(uint64_t a);
/** @brief The calls layer's start: the vectored handler. */
int rl_win_calls_init(void);
/** @brief Puts the safety net back in front of every vectored handler (after the guest added one first). */
void rl_win_net_first(void);
/** @brief Reads an image's import slots into the host address map. */
void rl_win_calls_add(const rl_win_desc *d);
/** @brief The current thread's object. */
win_thread *rl_win_self(void);
/** @brief The registered image holding guest address a, or NULL. */
const rl_win_desc *rl_win_module_of(uint64_t a);
/** @brief Registers the lifted image holding guest address a when it is loaded; returns it or NULL. */
const rl_win_desc *rl_win_find_module(uint64_t a);
/** @brief Runs guest code from fn until it returns to the address at the guest stack pointer. */
void rl_win_run(win_thread *w, uint64_t fn);
/** @brief The run counters for RELIFT_STATS; rl_win_stat_query counts the runtime's address queries (rl_win_query). */
extern uint64_t rl_win_stat_calls, rl_win_stat_callbacks, rl_win_stat_net, rl_win_stat_slab, rl_win_stat_query;
struct _MEMORY_BASIC_INFORMATION;
/** @brief VirtualQuery of guest or system address a, counted in rl_win_stat_query: nonzero when it answered. */
int rl_win_query(uint64_t a, struct _MEMORY_BASIC_INFORMATION *m);
/** @brief The loader generation: bumped at every image load and unload once the runtime started; UINT32_MAX while
 * loads are not watched, when nothing may be kept across calls. */
uint32_t rl_win_load_gen(void);

#endif
