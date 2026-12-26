/**
 * @file vita.h
 * @brief The PS Vita layer (a user process of the Vita's kernel as an
 * application sees it through its imports), over the core and the ARM32
 * layer: one process, its user memory map and memory blocks, its kernel
 * objects by UID, its threads on one run token, and the import dispatch by
 * library and function NID.
 *
 * Locking: every structure below is read and changed under one lock
 * (vita_lock). A guest thread is a host thread; it runs guest code only while
 * it holds the run token (vita_process.holder), the design of the Switch
 * layer's scheduler (runtime/guests/switch/ksched.c) and the 3DS layer's
 * kthread.c with one token: the ready thread of the highest priority (lowest
 * number) holds it, first come first served within a priority; a thread
 * gives it up when it blocks in an import, ends or delays, and gives it to a
 * thread of a higher priority that became ready at its next import or
 * preemption point.
 *
 * Error codes and structure layouts are the public vita-headers' (MIT):
 * psp2/kernel/error.h, psp2common/kernel/threadmgr.h and sysmem.h.
 */
#ifndef RELIFT_VITA_VITA_H
#define RELIFT_VITA_VITA_H

#include <relift/vita/run.h>

#include "arm32.h"
#include "core.h"
#include "vitamain.h"

#include <pthread.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** @brief Guest page size: the ARMv7 MMU's small page. */
#define VITA_PAGE 0x1000u

/**
 * @brief The user memory map. A module is loaded at 0x81000000 (relift-vita-
 * analyze's BASE: the address VitaSDK applications run at and the public
 * Vita memory map's user main memory). Memory blocks, thread stacks and TLS
 * come from the arena after it, 0x82000000 to 0xA0000000, at addresses this
 * layer picks: the console's own picks are not documented publicly and no
 * program may depend on them.
 */
#define VITA_MODULE_BASE 0x81000000u
#define VITA_ARENA_BASE 0x82000000u
#define VITA_ARENA_END 0xA0000000u

/** @brief Priorities a user thread may have (vita-headers: 64 to 191) and the default, 160 (SCE_KERNEL_DEFAULT_PRIORITY_USER relative 0). */
#define VITA_PRIO_HIGHEST 64
#define VITA_PRIO_LOWEST 191
#define VITA_PRIO_DEFAULT 160
/** @brief The relative priority base: a priority with this bit set is the default plus (value - 0x10000100). */
#define VITA_PRIO_RELATIVE 0x10000000u
#define VITA_PRIO_DEFAULT_USER 0x10000100u

/** @brief The main thread's stack: 256 KiB, VitaSDK's default sceUserMainThreadStackSize. */
#define VITA_MAIN_STACK 0x40000u
/** @brief Where a thread's entry returns to (its LR at the start): an address no code is lifted at; the return ends the thread with r0 as its exit status, as sceKernelExitThread does. */
#define VITA_THREAD_RETURN 0xFFFFFFF0u
/** @brief Bytes of TLS each thread gets (TPIDRURO points at its start). */
#define VITA_TLS_SIZE 0x800u
/** @brief Most kernel objects alive at once. */
#define VITA_OBJ_MAX 4096u
/** @brief Bytes of a name kept with an object (SCE_UID_NAMELEN is 31). */
#define VITA_NAME 32u

/** @name Error codes (psp2/kernel/error.h). */
/** @{ */
#define SCE_OK 0u
#define SCE_KERNEL_ERROR_INVALID_ARGUMENT 0x80020005u
#define SCE_KERNEL_ERROR_ILLEGAL_ADDR 0x80020006u
#define SCE_KERNEL_ERROR_ILLEGAL_SIZE 0x8002000Bu
#define SCE_KERNEL_ERROR_ILLEGAL_PATTERN 0x8002000Du
#define SCE_KERNEL_ERROR_ILLEGAL_COUNT 0x8002000Fu
#define SCE_KERNEL_ERROR_ILLEGAL_MODE 0x80020010u
#define SCE_KERNEL_ERROR_INVALID_UID 0x80024501u
#define SCE_KERNEL_ERROR_ILLEGAL_MEMBLOCK_TYPE 0x80024B01u
#define SCE_KERNEL_ERROR_ILLEGAL_MEMBLOCK_SIZE 0x80024B05u
#define SCE_KERNEL_ERROR_NO_MEMORY 0x8002710Bu
#define SCE_KERNEL_ERROR_CAN_NOT_WAIT 0x80028004u
#define SCE_KERNEL_ERROR_WAIT_TIMEOUT 0x80028005u
#define SCE_KERNEL_ERROR_WAIT_DELETE 0x80028006u
#define SCE_KERNEL_ERROR_UNKNOWN_THREAD_ID 0x80028021u
#define SCE_KERNEL_ERROR_ILLEGAL_THREAD_ID 0x80028022u
#define SCE_KERNEL_ERROR_ILLEGAL_PRIORITY 0x80028023u
#define SCE_KERNEL_ERROR_ILLEGAL_STACK_SIZE 0x80028024u
#define SCE_KERNEL_ERROR_NOT_DORMANT 0x80028028u
#define SCE_KERNEL_ERROR_UNKNOWN_EVF_ID 0x800280E1u
#define SCE_KERNEL_ERROR_EVF_MULTI 0x800280E2u
#define SCE_KERNEL_ERROR_UNKNOWN_SEMA_ID 0x80028101u
#define SCE_KERNEL_ERROR_SEMA_OVF 0x80028103u
#define SCE_KERNEL_ERROR_UNKNOWN_MUTEX_ID 0x80028141u
#define SCE_KERNEL_ERROR_MUTEX_RECURSIVE 0x80028142u
#define SCE_KERNEL_ERROR_MUTEX_LOCK_OVF 0x80028143u
#define SCE_KERNEL_ERROR_MUTEX_UNLOCK_UDF 0x80028144u
#define SCE_KERNEL_ERROR_MUTEX_NOT_OWNED 0x80028146u
#define SCE_KERNEL_ERROR_UNKNOWN_LW_MUTEX_ID 0x80028181u
#define SCE_KERNEL_ERROR_LW_MUTEX_RECURSIVE 0x80028182u
#define SCE_KERNEL_ERROR_LW_MUTEX_LOCK_OVF 0x80028183u
#define SCE_KERNEL_ERROR_LW_MUTEX_UNLOCK_UDF 0x80028184u
#define SCE_KERNEL_ERROR_LW_MUTEX_NOT_OWNED 0x80028186u
/** @} */

/** @name Attributes (psp2common/kernel/threadmgr.h). */
/** @{ */
#define VITA_ATTR_THREAD_PRIO 0x2000u
#define VITA_EVF_WAITMULTIPLE 0x1000u
#define VITA_EVF_WAITOR 1u
#define VITA_EVF_WAITCLEAR 2u
#define VITA_EVF_WAITCLEAR_PAT 4u
#define VITA_MUTEX_RECURSIVE 0x02u
/** @} */

/** @brief Kernel object kinds. */
typedef enum vita_kind {
    VITA_K_THREAD = 1,
    VITA_K_SEMA,
    VITA_K_MUTEX,
    VITA_K_LWMUTEX,
    VITA_K_EVF,
    VITA_K_MEMBLOCK,
    VITA_K_TTY,
    VITA_K_FILE,
    VITA_K_DIR,
} vita_kind;

/** @brief What every kernel object starts with. */
typedef struct vita_obj {
    vita_kind kind;
    uint32_t uid;
    uint32_t attr;
    char name[VITA_NAME];
} vita_obj;

/** @brief A counting semaphore. */
typedef struct vita_sema {
    vita_obj o;
    int32_t count;
    int32_t max;
} vita_sema;

typedef struct vita_thread vita_thread;

/** @brief A mutex, or the kernel side of a lightweight mutex (its work area's address in work). */
typedef struct vita_mutex {
    vita_obj o;
    vita_thread *owner;
    int32_t count;
    uint32_t work;
} vita_mutex;

/** @brief An event flag. */
typedef struct vita_evf {
    vita_obj o;
    uint32_t bits;
} vita_evf;

/** @brief A memory block. */
typedef struct vita_memblock {
    vita_obj o;
    uint32_t base;
    uint32_t size;
    uint32_t type;
} vita_memblock;

/** @brief Thread states. */
typedef enum { VITA_TS_DORMANT, VITA_TS_READY, VITA_TS_RUNNING, VITA_TS_WAITING, VITA_TS_DELETED } vita_tstate;

/** @brief A guest thread. */
struct vita_thread {
    vita_obj o;
    struct rl_thread *rt;
    rl_ctx *c;
    int32_t prio;
    vita_tstate state;
    pthread_cond_t cv;
    /** @brief Ready order within a priority (lower runs first). */
    int64_t seq;
    /** @brief The wait: the object, the order it began in, the count or pattern and mode it wants, and its end. */
    vita_obj *wobj;
    int64_t wseq;
    uint32_t wneed;
    uint32_t wmode;
    uint32_t wbits;
    bool wdone;
    uint32_t wresult;
    /** @brief Delete the thread when it ends (sceKernelExitDeleteThread). */
    bool delete_on_exit;
    int32_t exit_status;
    uint32_t entry;
    uint32_t stack_base;
    uint32_t stack_size;
    uint32_t tls;
    /** @brief The exclusive monitor's reservation. */
    bool excl;
    uint32_t excl_addr;
    unsigned excl_size;
    uint64_t excl_value;
    /** @brief CP15 c13 c0 2, the user read-write thread ID register. */
    uint32_t tid_rw;
    vita_thread *next;
};

/** @brief The process. */
typedef struct vita_process {
    rl_vm vm;
    bool vm_ready;
    pthread_mutex_t lock;
    /** @brief The thread holding the run token, or NULL. */
    vita_thread *holder;
    vita_thread *threads;
    uint32_t live;
    int64_t seq;
    vita_obj *objs[VITA_OBJ_MAX];
    /** @brief The next free arena address. */
    uint32_t arena;
    bool exiting;
    bool exited;
    uint32_t exit_code;
    pthread_cond_t exit_cv;
    const rl_vita_program *prog;
    /** @brief The host clock (rl_clock_ns) when the process started: process time 0. */
    uint64_t start_ns;
    /** @brief The terminal handles sceKernelGetStdin, GetStdout and GetStderr return (0 until first asked). */
    uint32_t std[3];
    /** @brief Where debug output goes besides the log (NULL for the log only). */
    void (*debug_out)(const char *s, size_t n);
} vita_process;

/** @brief The process (one per run). */
extern vita_process vita_p;

/** @name Kernel (kernel.c). */
/** @{ */
void vita_lock(void);
void vita_unlock(void);
/** @brief The guest thread of c. */
vita_thread *vita_self(rl_ctx *c);
/** @brief Parks the calling host thread for good (the process is ending). */
_Noreturn void vita_park(void);
/** @brief Sets the process state to a new process's. */
void vita_process_init(const rl_vita_program *p);
/** @brief Ends the process with code (the first call wins). */
void vita_process_exit(uint32_t code);
/** @brief Host monotonic deadline us microseconds from now. */
uint64_t vita_deadline_us(uint64_t us);
/** @brief The holder t waits on its wait until woken or the deadline (0: none) passes; then takes the token back. */
void vita_block(vita_thread *t, uint64_t deadline);
/** @brief Ends t's wait with result. */
void vita_wake(vita_thread *t, uint32_t result);
/** @brief The holder t sleeps us microseconds (0: yields to threads of its priority). */
void vita_delay(vita_thread *t, uint64_t us);
/** @brief Gives the token to a better ready thread, if any. */
void vita_resched_point(vita_thread *t);
/** @brief The waiting thread on o that is served next (priority order when o has VITA_ATTR_THREAD_PRIO), or NULL. */
vita_thread *vita_next_waiter(vita_obj *o);
/** @brief Adds o to the UID table. Returns 0, or -1 when full. */
int vita_obj_add(vita_obj *o, vita_kind kind, const char *name, uint32_t attr);
/** @brief The object of kind with uid, or NULL. */
vita_obj *vita_obj_get(uint32_t uid, vita_kind kind);
/** @brief Removes o from the UID table and wakes its waiters with SCE_KERNEL_ERROR_WAIT_DELETE. */
void vita_obj_remove(vita_obj *o);
/** @brief Creates a dormant thread: name, entry, priority, stack size, attributes. A UID or an error. */
uint32_t vita_thread_create(uint32_t name, uint32_t entry, uint32_t prio, uint32_t stack, uint32_t attr, vita_thread **out);
/** @brief Starts the dormant t with arglen bytes from argp copied to its stack. SCE_OK or an error. */
uint32_t vita_thread_start(vita_thread *t, uint32_t arglen, uint32_t argp);
/** @brief Ends the running thread t with status (from its body). */
void vita_thread_end(vita_thread *t, int32_t status);
/** @brief Starts the main thread at entry (under the lock). Returns 0 or -1. */
int vita_start_main(uint32_t entry);
/** @brief Runs the main thread at entry until the process ends; the exit code in *code. Returns 0 or -1. */
int vita_run_main(uint32_t entry, uint32_t *code);
/** @} */

/** @name Memory (sysmem.c). */
/** @{ */
/** @brief Reserves the address space and maps the module's segments. Returns 0 or -1. */
int vita_mem_init(const rl_vita_segment *segs, uint32_t count);
/** @brief Maps size bytes (whole pages) read-write from the arena, aligned to align; the address or 0. */
uint32_t vita_arena_alloc(uint32_t size, uint32_t align);
/** @brief Unmaps [addr, addr + size). */
void vita_arena_free(uint32_t addr, uint32_t size);
/** @brief Whether [addr, addr + size) is mapped readable (and writable when write). */
bool vita_mem_ok(uint32_t addr, uint32_t size, bool write);
/** @brief Copies guest memory out and in; false when not mapped. */
bool vita_read(uint32_t addr, void *dst, uint32_t size);
bool vita_write(uint32_t addr, const void *src, uint32_t size);
uint32_t vita_read32(uint32_t addr);
void vita_write32(uint32_t addr, uint32_t v);
/** @brief A guest string of at most n - 1 bytes into buf; false when not mapped. */
bool vita_read_str(uint32_t addr, char *buf, size_t n);
/** @} */

/** @brief An import function: runs with the thread's registers in c, the result in r0. Returns RL_OK or RL_PENDING. */
typedef int vita_hle_fn(rl_ctx *c, vita_thread *t);

/** @brief An implemented import. */
typedef struct vita_hle {
    uint32_t lib_nid;
    uint32_t fn_nid;
    const char *name;
    vita_hle_fn *fn;
} vita_hle;

/** @brief The implemented imports of the kernel libraries (threads.c), the memory ones (sysmem.c), the C library ones (clib.c), the process ones (process.c) and the debug terminal (io.c). */
extern const vita_hle vita_hle_threads[];
extern const uint32_t vita_hle_threads_count;
extern const vita_hle vita_hle_sysmem[];
extern const uint32_t vita_hle_sysmem_count;
extern const vita_hle vita_hle_clib[];
extern const uint32_t vita_hle_clib_count;
extern const vita_hle vita_hle_process[];
extern const uint32_t vita_hle_process_count;
extern const vita_hle vita_hle_io[];
extern const uint32_t vita_hle_io_count;

/** @brief The display (display.c), the controller and touch panels (ctrl.c) and the file system (fs.c). */
extern const vita_hle vita_hle_display[];
extern const uint32_t vita_hle_display_count;
extern const vita_hle vita_hle_ctrl[];
extern const uint32_t vita_hle_ctrl_count;
extern const vita_hle vita_hle_fs[];
extern const uint32_t vita_hle_fs_count;

/** @name Display (display.c). */
/** @{ */
/** @brief The run's options. */
typedef struct vita_display_opts {
    /** @brief The window's title. */
    const char *title;
    /** @brief No window, even when the host has a display. */
    bool headless;
    /** @brief --png: the screen at the end of the run (as it last showed a picture). */
    const char *png;
    /** @brief --png-dir with --png-every: frames as DIR/frameNNNNNN.png. */
    const char *png_dir;
    uint32_t png_every;
    /** @brief --frames: the run ends after this many frames (0: when the program ends). */
    uint32_t frames;
} vita_display_opts;
/** @brief Starts the main thread at entry and refreshes the screen until the process ends; the exit code in *code. Returns 0 or -1. */
int vita_display_run(const vita_display_opts *o, uint32_t entry, uint32_t *code);
/** @brief The frames shown since the run began (the vertical blank count). */
uint64_t vita_vcount(void);
/** @brief The holder t waits until the vertical blank count reaches vcount. */
void vita_vblank_wait(vita_thread *t, uint64_t vcount);
/** @} */

/** @name Controller (ctrl.c). */
/** @{ */
bool vita_ctrl_declare(void);

/** @brief Takes the pad and touch samples of vertical blank vcount (from the display's thread, under the lock). */
void vita_ctrl_vblank(uint64_t vcount);
/** @} */

/** @name File system (fs.c). */
/** @{ */
/** @brief Sets the host folders: app0: (the app tree, read only) and the name the writable folders are saved under. */
void vita_fs_configure(const char *app_dir, const char *name);
/** @brief Whether path names a device fs.c serves (app0:, ux0:data, savedata0:). */
bool vita_fs_serves(const char *path);
/** @brief sceIoOpen of a path fs.c serves: a file descriptor or an error. */
uint32_t vita_fs_open(const char *path, uint32_t flags, uint32_t mode);
/** @brief sceIoRead, sceIoWrite and sceIoClose of a file fs.c opened; false when fd is not one. */
bool vita_fs_read(uint32_t fd, uint32_t buf, uint32_t n, uint32_t *r);
bool vita_fs_write(uint32_t fd, uint32_t buf, uint32_t n, uint32_t *r);
bool vita_fs_close(uint32_t fd, uint32_t *r);
/** @} */

/** @name Error codes of the file system (SCE_ERROR_ERRNO_*: 0x80010000 plus newlib's errno). */
/** @{ */
#define VITA_ENOENT 0x80010002u
#define VITA_EIO 0x80010005u
#define VITA_EBADF 0x80010009u
#define VITA_ENOMEM 0x8001000Cu
#define VITA_EACCES 0x8001000Du
#define VITA_EFAULT 0x8001000Eu
#define VITA_EEXIST 0x80010011u
#define VITA_ENOTDIR 0x80010014u
#define VITA_EISDIR 0x80010015u
#define VITA_EINVAL 0x80010016u
#define VITA_EMFILE 0x80010018u
#define VITA_ENOSPC 0x8001001Cu
#define VITA_EROFS 0x8001001Eu
#define VITA_ENOTEMPTY 0x8001005Au
#define VITA_ENAMETOOLONG 0x8001005Bu
/** @} */

/** @brief Stops the program with a report saying what (imports.c): the process ends; returns what the import returns. */
int vita_stop(rl_ctx *c, const char *what);

/** @brief Argument i of an import under the procedure call standard: r0 to r3, then the stack. */
uint32_t vita_arg(rl_ctx *c, unsigned i);

/** @brief Library NIDs (vita-headers db/360). */
#define VITA_LIB_SCELIBKERNEL 0xCAE9ACE6u
#define VITA_LIB_SCETHREADMGR 0x859A24B1u
#define VITA_LIB_SCESYSMEM 0x37FE725Au
#define VITA_LIB_SCEIOFILEMGR 0xF2FF276Eu
#define VITA_LIB_SCEPROCESSMGR 0x2DD91812u
#define VITA_LIB_SCEDISPLAY 0x5ED8F994u
#define VITA_LIB_SCEDISPLAYUSER 0x4FAACD11u
#define VITA_LIB_SCECTRL 0xD197E3C7u
#define VITA_LIB_SCETOUCH 0x3E4F4A81u

#endif