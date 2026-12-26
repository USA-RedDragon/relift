/**
 * @file psp_int.h
 * @brief The PSP machine's state, shared by psp.c, hle.c, kernel.c and io.c:
 * the kernel objects of the high-level firmware (threads, semaphores, event
 * flags, mutexes, callbacks, memory blocks, open files) and the helpers the
 * HLE functions use to read their arguments and guest memory.
 */
#ifndef RELIFT_PSP_INT_H
#define RELIFT_PSP_INT_H

#include "psp.h"

#include "fiber.h"

#include <relift/psp/hle.h>

#include <stdio.h>
#include <string.h>

/** @brief Most kernel threads alive at once. */
#define RL_PSP_THREADS 128u
/** @brief Most kernel objects other than threads alive at once. */
#define RL_PSP_OBJECTS 2048u
/** @brief Most memory blocks allocated at once. */
#define RL_PSP_BLOCKS 256u
/** @brief Most open files and directories. */
#define RL_PSP_FILES 64u
/** @brief Most mount points. */
#define RL_PSP_MOUNTS 8u

/** @brief The firmware's error codes (pspsdk's pspkerror.h, and the newer ones the pspautotests expected outputs show). */
enum {
    PSP_ERROR = 0x80020001u,
    PSP_ILLEGAL_CONTEXT = 0x80020064u,
    PSP_UNKNOWN_UID = 0x800200D2u,
    PSP_SYSTEMPARAM_FAIL = 0x80110103u,
    PSP_ILLEGAL_ADDR = 0x800200D3u,
    PSP_ILLEGAL_PARTITION = 0x800200D6u,
    PSP_MEMBLOCK_ALLOC_FAILED = 0x800200D9u,
    PSP_NO_MEMORY = 0x80020190u,
    PSP_ILLEGAL_ATTR = 0x80020191u,
    PSP_ILLEGAL_ENTRY = 0x80020192u,
    PSP_ILLEGAL_PRIORITY = 0x80020193u,
    PSP_ILLEGAL_STACK_SIZE = 0x80020194u,
    PSP_ILLEGAL_MODE = 0x80020195u,
    PSP_ILLEGAL_THID = 0x80020197u,
    PSP_UNKNOWN_THID = 0x80020198u,
    PSP_UNKNOWN_SEMID = 0x80020199u,
    PSP_UNKNOWN_EVFID = 0x8002019Au,
    PSP_UNKNOWN_ALMID = 0x8002019Fu,
    PSP_UNKNOWN_CBID = 0x800201A1u,
    PSP_DORMANT = 0x800201A2u,
    PSP_SUSPEND = 0x800201A3u,
    PSP_NOT_DORMANT = 0x800201A4u,
    PSP_NOT_SUSPEND = 0x800201A5u,
    PSP_NOT_WAIT = 0x800201A6u,
    PSP_CAN_NOT_WAIT = 0x800201A7u,
    PSP_WAIT_TIMEOUT = 0x800201A8u,
    PSP_WAIT_CANCEL = 0x800201A9u,
    PSP_RELEASE_WAIT = 0x800201AAu,
    PSP_THREAD_TERMINATED = 0x800201ACu,
    PSP_SEMA_ZERO = 0x800201ADu,
    PSP_SEMA_OVF = 0x800201AEu,
    PSP_EVF_COND = 0x800201AFu,
    PSP_EVF_MULTI = 0x800201B0u,
    PSP_EVF_ILPAT = 0x800201B1u,
    PSP_WAIT_DELETE = 0x800201B5u,
    PSP_ILLEGAL_MEMBLOCK = 0x800201B6u,
    PSP_ILLEGAL_MEMSIZE = 0x800201B7u,
    PSP_ILLEGAL_SIZE = 0x800201BCu,
    PSP_ILLEGAL_COUNT = 0x800201BDu,
    PSP_UNKNOWN_MUTEXID = 0x800201C3u,
    PSP_MUTEX_LOCKED = 0x800201C4u,
    PSP_MUTEX_UNLOCKED = 0x800201C5u,
    PSP_MUTEX_LOCK_OVERFLOW = 0x800201C6u,
    PSP_MUTEX_UNLOCK_UNDERFLOW = 0x800201C7u,
    PSP_MUTEX_RECURSIVE = 0x800201C8u,
    PSP_LWMUTEX_NOT_FOUND = 0x800201CAu,
    PSP_LWMUTEX_LOCKED = 0x800201CBu,
    PSP_LWMUTEX_UNLOCKED = 0x800201CCu,
    PSP_LWMUTEX_LOCK_OVERFLOW = 0x800201CDu,
    PSP_LWMUTEX_UNLOCK_UNDERFLOW = 0x800201CEu,
    PSP_LWMUTEX_RECURSIVE = 0x800201CFu,
    PSP_ENOENT = 0x80010002u,
    PSP_EBADF = 0x80010009u,
    PSP_EINVAL = 0x80010016u,
    PSP_EMFILE = 0x80010018u,
    PSP_ENODEV = 0x80020321u,
};

/** @brief Thread states (pspthreadman.h PspThreadStatus). */
enum {
    PSP_RUNNING = 1,
    PSP_READY = 2,
    PSP_WAITING = 4,
    PSP_SUSPENDED = 8,
    PSP_DORMANT_STATE = 16,
    PSP_DEAD = 32,
};

/** @brief Wait types (pspthreadman.h PspThreadWaitType, plus mutexes). */
enum {
    PSP_WAIT_NONE = 0,
    PSP_WAIT_SLEEP = 1,
    PSP_WAIT_DELAY = 2,
    PSP_WAIT_SEMA = 3,
    PSP_WAIT_EVF = 4,
    PSP_WAIT_THREADEND = 9,
    PSP_WAIT_MUTEX = 12,
    PSP_WAIT_LWMUTEX = 13,
};

/** @brief The kinds of kernel objects other than threads. */
enum {
    PSP_OBJ_FREE = 0,
    PSP_OBJ_SEMA,
    PSP_OBJ_EVF,
    PSP_OBJ_MUTEX,
    PSP_OBJ_LWMUTEX,
    PSP_OBJ_CALLBACK,
    PSP_OBJ_ALARM,
};

/** @brief A kernel thread: a guest context on a host fiber. */
typedef struct rl_psp_thread {
    uint32_t uid;
    char name[32];
    uint32_t attr, status, entry, stack, stack_size, gp, init_prio, prio;
    uint32_t wait_type, wait_id;
    int32_t wakeups;
    uint32_t exit_status;
    uint32_t release_count;
    /** @brief Order in its priority's ready queue: lower runs first. */
    int64_t seq;
    /** @brief Order of its wait: lower is woken first. */
    uint64_t wait_seq;
    /** @brief In a wait that has not ended. */
    bool waiting;
    /** @brief The wait ended (wait_result holds its result). */
    bool woken;
    /** @brief The wait runs callbacks. */
    bool cb_wait;
    /** @brief How many callbacks of the thread run now, one inside another. */
    uint32_t in_callback;
    /** @brief A callback of the thread was notified while its CB wait had not ended: the wait runs it. */
    bool cb_due;
    int32_t wait_result;
    /** @brief The virtual time the wait times out, 0 for none. */
    uint64_t deadline;
    /** @brief Wait arguments (count, bits, mode, out pointer). */
    uint32_t wa, wb, wc;
    struct rl_thread *rt;
    rl_fiber fiber;
    /** @brief The fiber has a stack of its own (not the host thread's). */
    bool own_fiber;
    /** @brief The fiber ended and its stack waits to be freed. */
    bool zombie;
    /** @brief Delete the thread once its fiber is freed. */
    bool delete_after;
    /** @brief The clock budget the thread's context was last given: what it spent since is its guest instructions. */
    int64_t budget_set;
    /** @brief Guest instructions run that make less than a microsecond. */
    uint64_t insn_frac;
    /** @brief The vertical blank the thread's last vertical blank wait ended at (sceDisplayWaitVblankStartMulti counts from it). */
    uint64_t vblank_seen;
} rl_psp_thread;

/** @brief A kernel object other than a thread. */
typedef struct rl_psp_obj {
    uint32_t uid, kind;
    char name[32];
    uint32_t attr;
    int32_t init, count, max;
    uint32_t owner, fn, common, arg, workarea;
    int32_t notify_count;
    /** @brief An alarm's virtual time to go off, and its schedule: the time it was set for, without the delays. */
    uint64_t at, len;
} rl_psp_obj;

/** @brief An allocated memory block of the user partition. */
typedef struct rl_psp_block {
    uint32_t uid, addr, size;
    char name[32];
} rl_psp_block;

/** @brief An open file or directory. */
typedef struct rl_psp_file {
    FILE *f;
    void *dir;
    char path[512];
    bool used;
} rl_psp_file;

struct rl_psp {
    /** @brief The memory window at physical addresses. */
    uint8_t *mem;
    /** @brief The first guest thread (module_start's). */
    struct rl_thread *t;
    /** @brief Where writes to stdout and stderr go. */
    rl_psp_sink *sink;
    /** @brief Its argument. */
    void *sink_user;
    /** @brief The next kernel object id. */
    uint32_t next_uid;
    /** @brief The exit callback the program registered, 0 for none. */
    uint32_t exit_callback;
    /** @brief The module image's range, kept out of the allocator. */
    uint32_t image_lo, image_hi;
    /** @brief The module's gp. */
    uint32_t gp;
    rl_psp_thread *threads[RL_PSP_THREADS];
    rl_psp_thread *cur;
    rl_psp_obj objs[RL_PSP_OBJECTS];
    rl_psp_block blocks[RL_PSP_BLOCKS];
    uint32_t nblocks;
    int64_t head_seq, tail_seq;
    uint64_t wait_seq;
    /** @brief Virtual time in microseconds. */
    uint64_t now;
    bool dispatch_off;
    uint32_t intr_off;
    /** @brief An alarm handler runs: the kernel calls it makes switch no threads. */
    bool in_intr;
    /** @brief A timeout or an alarm made a thread ready since the last dispatch the clock allowed. */
    bool timer_woke;
    uint32_t sdk_version, compiler_version;
    rl_psp_file files[RL_PSP_FILES];
    /** @brief Device prefix ("ms0:") and host directory of each mount. */
    char mount_dev[RL_PSP_MOUNTS][16];
    char mount_dir[RL_PSP_MOUNTS][512];
    uint32_t nmounts;
    char cwd[512];
};

/** @brief Argument n (a0 to a3, then t0 to t3). */
static inline uint32_t rl_psp_arg(const rl_ctx *c, unsigned n) { return c->r[4 + n]; }
/** @brief Sets the result in v0. */
static inline void rl_psp_ret(rl_ctx *c, uint32_t v) { c->r[2] = v; }
/** @brief The host address of len bytes at guest address va, or NULL when they are not plain memory. */
static inline uint8_t *rl_psp_ptr(rl_psp *m, uint32_t va, uint32_t len)
{
    return va && rl_psp_plain(va, len) ? m->mem + (va & RL_PSP_PHYS_MASK) : NULL;
}
static inline uint32_t rl_psp_rd32(rl_psp *m, uint32_t va)
{
    uint32_t v = 0;
    uint8_t *p = rl_psp_ptr(m, va, 4);
    if (p)
        memcpy(&v, p, 4);
    return v;
}
static inline void rl_psp_wr32(rl_psp *m, uint32_t va, uint32_t v)
{
    uint8_t *p = rl_psp_ptr(m, va, 4);
    if (p)
        memcpy(p, &v, 4);
}
/** @brief Copies the guest string at va (at most n - 1 bytes); returns false when va is not memory. */
bool rl_psp_str(rl_psp *m, uint32_t va, char *out, size_t n);

/** @brief Serves a thread manager, sysmem or time function; returns false when id is not one. */
bool rl_psp_kernel_hle(rl_psp *m, rl_ctx *c, uint32_t id, int *rc);
/** @brief Serves a file function; returns false when id is not one. */
bool rl_psp_io_hle(rl_psp *m, rl_ctx *c, uint32_t id, int *rc);
/** @brief Makes the calling host thread's first guest thread the kernel's current thread, with its stack allocated. */
int rl_psp_kernel_start(rl_psp *m, rl_ctx *c);
/** @brief Ends the current thread after its entry returned (or the program stopped) and runs the others; never returns. */
_Noreturn void rl_psp_thread_end(rl_psp *m, int r);
/** @brief Turns the guest instructions the current thread ran since it was last given a budget into virtual time. */
void rl_psp_account(rl_psp *m);
/** @brief Gives the current thread's context the budget of instructions until the first timeout. */
void rl_psp_arm(rl_psp *m);
/**
 * @brief At a kernel call or a sync point: accounts the caller's
 * instructions, runs the alarms that are due and, when a timeout or an alarm
 * made a thread ready, lets it preempt the caller, as the timer interrupt's
 * return does. A thread another call made ready waits for a call that
 * dispatches.
 */
void rl_psp_enter(rl_psp *m);
/** @brief Advances virtual time by us microseconds and wakes the waits that time out. */
void rl_psp_tick(rl_psp *m, uint64_t us);

/**
 * @brief The current thread waits until virtual time at (a CB wait runs its
 * notified callbacks meanwhile); returns 0, or PSP_CAN_NOT_WAIT while
 * dispatch is suspended.
 */
int32_t rl_psp_wait_until(rl_psp *m, rl_ctx *c, uint64_t at, bool cb);
/**
 * @brief Calls the guest function fn(a0, a1) as an interrupt handler: on the
 * current thread's context with its registers kept and no thread switch
 * while it runs; returns its v0. The current thread must have a context.
 */
uint32_t rl_psp_intr_call(rl_psp *m, uint32_t fn, uint32_t a0, uint32_t a1);

#endif
