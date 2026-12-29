/**
 * @file ctr.h
 * @brief The Nintendo 3DS kernel layer (Horizon, ARM11 kernel 11.x as an
 * application sees it), over the core and the ARM32 layer: one process, its
 * address space, its kernel objects and handles, its threads on the
 * per-core run token, the IPC core and the srv: port.
 *
 * Locking: every kernel structure below is read and changed under one lock
 * (ctr_lock). A guest thread is a host thread; it runs guest code only while
 * it holds its core's run token (ctr_core.holder), the design of the Switch
 * layer's scheduler (runtime/guests/switch/ksched.c): strict priority per
 * core, the token given up when the holder blocks in the kernel, and taken
 * from it at its next SVC or preemption point when a thread of a higher
 * priority becomes ready on its core. Threads of the same priority are not
 * time sliced, as on the console's application core.
 */
#ifndef RELIFT_3DS_CTR_H
#define RELIFT_3DS_CTR_H

#include <relift/3ds/run.h>

#include "arm32.h"
#include "ctrmain.h"
#include "core.h"

#include <pthread.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** @brief The ARM11's tick rate (svcGetSystemTick), the console's 268111856 Hz. */
#define CTR_TICK_HZ 268111856ull

/** @brief Guest page size. */
#define CTR_PAGE 0x1000u

/** @name The application's address map (3dbrew, Memory layout). */
/** @{ */
#define CTR_CODE_BASE 0x00100000u
#define CTR_HEAP_BASE 0x08000000u
#define CTR_HEAP_END 0x10000000u
#define CTR_STACK_TOP 0x10000000u
#define CTR_SHARED_BASE 0x10000000u
#define CTR_SHARED_END 0x14000000u
#define CTR_LINEAR_BASE 0x14000000u
#define CTR_LINEAR_END 0x1C000000u
#define CTR_FCRAM_PHYS 0x20000000u
/** @brief Where APT's shared font block lives: the start of the system memory region, past the application's 64 MiB of linear memory. */
#define CTR_SHARED_FONT 0x18000000u
#define CTR_CONFIG_MEM 0x1FF80000u
#define CTR_SHARED_PAGE 0x1FF81000u
#define CTR_TLS_BASE 0x1FF82000u
#define CTR_TLS_SIZE 0x200u
#define CTR_TLS_SLOTS 64u
#define CTR_CMDBUF 0x80u
/** @} */

/** @name Pseudo handles. */
/** @{ */
#define CTR_CUR_THREAD 0xFFFF8000u
#define CTR_CUR_PROCESS 0xFFFF8001u
/** @} */

/** @name Result codes (3dbrew, Error codes). */
/** @{ */
#define CTR_OK 0u
#define CTR_TIMEOUT 0x09401BFEu
#define CTR_INVALID_POINTER 0xD8E007F6u
#define CTR_INVALID_HANDLE 0xD8E007F7u
#define CTR_INVALID_ADDRESS 0xE0E01BF5u
#define CTR_INVALID_ADDRESS_STATE 0xE0A01BF5u
#define CTR_INVALID_SIZE 0xE0E01BF2u
#define CTR_INVALID_ENUM 0xF8C007F4u
#define CTR_INVALID_COMBINATION 0xE0E01BEEu
#define CTR_OUT_OF_RANGE 0xE0E01BFDu
#define CTR_OUT_OF_MEMORY 0xD86007F3u
#define CTR_OUT_OF_HANDLES 0xD8600413u
#define CTR_NOT_OWNER 0xD8E0041Fu
#define CTR_LIMIT 0xD8E007FDu
#define CTR_NOT_FOUND 0xD88007FAu
#define CTR_WRONG_ARG 0xE0E01BFAu
#define CTR_SRV_NOT_REGISTERED 0xD8E06406u
#define CTR_SESSION_CLOSED 0xC920181Au
/** @} */

/** @name MemState values (QueryMemory). */
/** @{ */
enum {
    CTR_MS_FREE = 0,
    CTR_MS_RESERVED = 1,
    CTR_MS_IO = 2,
    CTR_MS_STATIC = 3,
    CTR_MS_CODE = 4,
    CTR_MS_PRIVATE = 5,
    CTR_MS_SHARED = 6,
    CTR_MS_CONTINUOUS = 7,
    CTR_MS_ALIASED = 8,
    CTR_MS_ALIAS = 9,
    CTR_MS_ALIASCODE = 10,
    CTR_MS_LOCKED = 11
};
/** @} */

/** @name MemPerm bits. */
/** @{ */
enum { CTR_PERM_R = 1, CTR_PERM_W = 2, CTR_PERM_X = 4, CTR_PERM_DONTCARE = 0x10000000 };
/** @} */

/** @brief What an rl_vm block's tag holds: the 3DS memory state and permission. */
static inline uint64_t ctr_tag(uint32_t state, uint32_t perm) { return (uint64_t)state | (uint64_t)(perm & 7u) << 8; }

/** @brief Kernel object kinds. */
typedef enum ctr_kind {
    CTR_K_PROCESS = 1,
    CTR_K_THREAD,
    CTR_K_MUTEX,
    CTR_K_SEMAPHORE,
    CTR_K_EVENT,
    CTR_K_TIMER,
    CTR_K_ARBITER,
    CTR_K_MEMBLOCK,
    CTR_K_SESSION,
    CTR_K_RESLIMIT,
    CTR_K_GUEST_CLIENT,
    CTR_K_GUEST_SERVER,
    CTR_K_PORT_CLIENT,
    CTR_K_PORT_SERVER
} ctr_kind;

/** @brief Reset types of events and timers. */
enum { CTR_RESET_ONESHOT = 0, CTR_RESET_STICKY = 1, CTR_RESET_PULSE = 2 };

typedef struct ctr_thread ctr_thread;
typedef struct ctr_session ctr_session;

/** @brief The part every kernel object starts with. */
typedef struct ctr_obj {
    ctr_kind kind;
    /** @brief References: handles and the kernel's own. */
    uint32_t refs;
    /** @brief Frees the kind's state (not the object), or NULL. */
    void (*drop)(struct ctr_obj *o);
} ctr_obj;

typedef struct ctr_guest_port ctr_guest_port;

#define CTR_IPC_MAP_MAX 31u

typedef struct ctr_ipc_mapping {
    uint32_t source, target, descriptor, span, head, tail;
    uint32_t backing_offset;
    ctr_obj *shared_owner;
    const char *failure;
} ctr_ipc_mapping;

/** @brief One endpoint; the server tracks the client and receiving threads of its active request. */
typedef struct ctr_guest_session {
    ctr_obj o;
    struct ctr_guest_session *peer;
    ctr_thread *request;
    ctr_thread *request_tail;
    ctr_thread *receiver;
    uint32_t mapped_count;
    ctr_ipc_mapping mapped[CTR_IPC_MAP_MAX];
    ctr_guest_port *port;
    ctr_guest_port *queued_on;
    struct ctr_guest_session *next_pending;
} ctr_guest_session;

/** @brief A port endpoint; the server owns the receive queue and a reference to the client endpoint. */
struct ctr_guest_port {
    ctr_obj o;
    ctr_guest_port *peer;
    ctr_guest_session *pending;
    uint32_t active, limit;
    char name[9];
};

/** @brief A mutex: its owner and lock count. */
typedef struct ctr_mutex {
    ctr_obj o;
    ctr_thread *owner;
    struct ctr_mutex *owned_next;
    uint32_t count;
} ctr_mutex;

/** @brief A semaphore. */
typedef struct ctr_semaphore {
    ctr_obj o;
    int32_t count, max;
} ctr_semaphore;

/** @brief An event or a timer: signaled state and reset type; a timer's schedule. */
typedef struct ctr_event {
    ctr_obj o;
    uint32_t reset;
    bool signaled;
    /** @brief Timer: the next expiry in host ns, 0 when not armed. */
    uint64_t due;
    /** @brief Timer: the period in ns, 0 for one expiry. */
    uint64_t period;
} ctr_event;

/** @brief A memory block: guest range it was created on (0 for kernel-allocated), its backing and where it is mapped. */
typedef struct ctr_memblock {
    ctr_obj o;
    uint32_t addr, size, my_perm, other_perm;
    struct ctr_memblock *backing;
    uint32_t backing_offset;
    struct ctr_backing_run *runs;
    uint32_t run_count;
    /** @brief Backing for a block the kernel allocated, mapped where the process maps it. */
    rl_shm shm;
    bool has_shm;
    /** @brief Where the process mapped it, 0 for nowhere. */
    uint32_t mapped;
    /**
     * @brief For a kernel block that lives at one address of the process (the shared font in the linear region):
     * that address, where a map at address 0 puts it; 0 for a block mapped only in the shared memory region.
     */
    uint32_t fixed;
    /**
     * @brief The mapping is private guest pages holding the block's bytes, not the shared object (a host page larger
     * than the block's, so the object cannot be mapped there); shm.host is out of date until the unmap copies back.
     */
    bool private_map;
    struct ctr_memblock *next_backing;
    uint32_t live_pages;
    uint8_t retired[];
} ctr_memblock;

/**
 * @brief A host service's command handler: reads the request from the command buffer at cmd (64 words, guest byte
 * order already converted), writes the reply there. Returns CTR_OK, or RL_PENDING-style stop: a nonzero value means
 * the program stops (the handler wrote a report).
 */
typedef int ctr_service_fn(rl_ctx *c, ctr_session *s, uint32_t *cmd);

/** @brief A service the runtime implements. */
typedef struct ctr_service {
    /** @brief The name a client asks srv: for (at most 8 bytes). */
    const char *name;
    ctr_service_fn *handle;
    /** @brief Names a command id (cmd >> 16) for reports, or NULL. */
    const char *(*command_name)(uint32_t id);
} ctr_service;

/** @brief A client session to a host service (or to the srv: port). */
struct ctr_session {
    ctr_obj o;
    const ctr_service *service;
    /** @brief The service's state for this session. */
    void *state;
};

/** @brief Thread states. */
typedef enum { CTR_TS_READY, CTR_TS_RUNNING, CTR_TS_WAITING, CTR_TS_DEAD } ctr_tstate;

/** @brief Most handles one wait takes (svcWaitSynchronizationN). */
#define CTR_WAIT_MAX 256

/** @brief A guest thread. */
struct ctr_thread {
    ctr_obj o;
    struct rl_thread *rt;
    rl_ctx *c;
    uint32_t dsp_work_left;
    uint32_t id;
    int32_t prio;
    int32_t core;
    int32_t ideal_core;
    int32_t base_prio;
    uint32_t tls;
    uint32_t slot;
    ctr_tstate state;
    pthread_cond_t cv;
    /** @brief Ready order within a priority (lower runs first). */
    int64_t seq;
    ctr_mutex *owned_mutexes;
    uint32_t ipc_received;
    ctr_thread *ipc_next;
    bool mvd_waiting;
    bool srv_port_waiting;
    /** @brief The wait: its objects, whether all must be ready, the index of the one that was, its result. */
    ctr_obj *wobj[CTR_WAIT_MAX];
    int32_t wn;
    int32_t wait_refs;
    ctr_obj *arb_ref;
    bool wall;
    bool wdone;
    int32_t windex;
    uint32_t wresult;
    /** @brief An address-arbiter wait: the arbiter and address, or NULL. */
    ctr_obj *warb;
    uint32_t waddr;
    /** @brief The exclusive monitor's reservation. */
    bool excl;
    uint32_t excl_addr;
    unsigned excl_size;
    uint64_t excl_value;
    /** @brief CP15 c13 c0 2, the user read-write thread ID register. */
    uint32_t tid_rw;
    uint32_t entry, arg, stack;
    ctr_thread *next;
};

/** @brief A core's run token. */
typedef struct ctr_core {
    ctr_thread *holder;
} ctr_core;

/** @brief Cores an application may run threads on: 0 (application core) and 1 (system core). */
#define CTR_CORES 2

/** @brief A segment of the program the loader maps. */
typedef rl_3ds_segment ctr_segment;

/** @brief Resource limit categories (svcGetResourceLimitLimitValues). */
enum { CTR_RL_COUNT = 10 };

/** @brief The process. */
typedef struct ctr_srv_notifications {
    ctr_semaphore *semaphore;
    uint32_t subscribed[17];
    uint32_t pending[16];
    unsigned subscriptions, head, count;
} ctr_srv_notifications;

typedef struct ctr_srv_port_entry {
    ctr_guest_port *client;
    char name[9];
    bool named;
} ctr_srv_port_entry;

typedef struct ctr_runtime_profile {
    rl_3ds_model model;
    uint32_t appmem_type, appmem_size, sysmem_size, basemem_size;
    uint32_t linear_base, linear_size, linear_alloc_size;
} ctr_runtime_profile;

typedef struct ctr_process {
    ctr_obj o;
    const ctr_runtime_profile *profile;
    uint8_t new_cpu_config;
    ctr_session *mvd_session;
    rl_vm vm;
    bool vm_ready;
    /** @brief The kernel lock (recursive: a service may call kernel helpers). */
    pthread_mutex_t lock;
    ctr_core cores[CTR_CORES];
    ctr_thread *threads;
    uint32_t live;
    uint32_t next_tid;
    int64_t seq;
    uint64_t tls_used;
    /** @brief Handle table: objects and generations by index (handle = gen << 15 | index). */
    ctr_obj **handles;
    uint16_t *gens;
    uint32_t handle_cap;
    uint32_t handle_count;
    uint32_t handle_peak;
    /** @brief Committed bytes (resource limit COMMIT) and the next linear heap address. */
    uint64_t committed;
    uint32_t linear_next;
    uint32_t stack_bottom;
    struct ctr_heap_alias *heap_aliases;
    ctr_memblock *private_backings, *mapped_blocks;
    uint64_t limit[CTR_RL_COUNT];
    uint64_t current[CTR_RL_COUNT];
    ctr_obj reslimit;
    /** @brief Host ns at boot: tick 0. */
    uint64_t boot_ns;
    /** @brief Exit: requested, done, and the code. */
    bool exiting;
    bool exited;
    uint32_t exit_code;
    pthread_cond_t exit_cv;
    /** @brief Timers: their list and the host thread that fires them. */
    ctr_event *timers[64];
    uint32_t timer_count;
    pthread_cond_t timer_cv;
    pthread_t timer_thread;
    bool timer_running;
    /** @brief The services srv: hands out, and the names the program may ask for (NULL: any, as for a 3DSX). */
    const ctr_service *const *services;
    uint32_t service_count;
    ctr_srv_notifications notifications;
    ctr_srv_port_entry srv_ports[0xA0];
    uint32_t srv_port_count;
    const rl_3ds_identity *identity;
    const char *const *allowed;
    uint32_t allowed_count;
    uint32_t y2r_coefficients[4], y2r_dithering_weights[8];
    bool y2r_dithering_weights_written;
    uint8_t y2r_formats[4], y2r_format_written, y2r_done;
    uint16_t y2r_width, y2r_lines, y2r_alpha;
    bool y2r_alpha_written, y2r_coefficients_written;
    struct ctr_y2r_dma {
        uint32_t addr, size;
        uint16_t unit, gap;
    } y2r_dma[5];
    const rl_3ds_dsp *uploads;
    /** @brief Where OutputDebugString text goes besides the log (NULL for the log only). */
    void (*debug_out)(const char *s, size_t n);
    uint32_t pid;
} ctr_process;

/** @brief The process (one per run). */
extern ctr_process ctr_p;

/** @brief Takes and drops the kernel lock. */
void ctr_lock(void);
void ctr_unlock(void);

/** @brief The guest thread of c. */
ctr_thread *ctr_self(rl_ctx *c);

/** @name Memory (mem.c). */
/** @{ */
/** @brief Reserves the address space and maps config memory, the shared page and the segments. Returns 0 or -1. */
int ctr_mem_init(const ctr_segment *segs, uint32_t count, uint32_t stack_size);
bool ctr_linear_range(uint32_t at, uint32_t size);
uint32_t ctr_linear_to_phys(uint32_t address);
uint32_t ctr_linear_from_phys(uint32_t address, uint32_t size);
uint32_t ctr_linear_phys_offset(void);
bool ctr_ipc_map(ctr_ipc_mapping *m, uint32_t source, uint32_t descriptor);
bool ctr_ipc_unmap(const ctr_ipc_mapping *m);
bool ctr_ipc_can_copy_back(const ctr_ipc_mapping *m);
bool ctr_ipc_copy_back(const ctr_ipc_mapping *m);
/** @brief Releases process backing references, leaving existing VM views intact. */
void ctr_mem_release_backings(void);
/** @brief Frees the address space. */
void ctr_mem_fini(void);
/** @brief svcControlMemory: op, addr0, addr1, size, perm; the address in *out. */
uint32_t ctr_control_memory(uint32_t op, uint32_t addr0, uint32_t addr1, uint32_t size, uint32_t perm, uint32_t *out);
/** @brief Maps or unmaps a non-executable private heap alias; false requires a named stop. */
bool ctr_heap_alias_change(uint32_t op, uint32_t dst, uint32_t src, uint32_t size, uint32_t perm);
/** @brief svcQueryMemory at addr: base, size, perm, state. */
uint32_t ctr_query_memory(uint32_t addr, uint32_t out[4]);
/** @brief Whether [addr, addr + size) is mapped readable (and writable when write). */
bool ctr_mem_ok(uint32_t addr, uint32_t size, bool write);
/** @brief Copies guest memory out and in through the kernel path; false when not mapped. */
bool ctr_read(uint32_t addr, void *dst, uint32_t size);
bool ctr_write(uint32_t addr, const void *src, uint32_t size);
uint32_t ctr_read32(uint32_t addr);
void ctr_write32(uint32_t addr, uint32_t v);
/** @brief Refreshes the clock fields of the shared page. */
void ctr_shared_page_update(void);
/** @brief Maps a page of TLS slots that holds tls. */
int ctr_tls_map(uint32_t tls);
/** @brief svcCreateMemoryBlock / svcMapMemoryBlock / svcUnmapMemoryBlock. */
uint32_t ctr_memblock_create(uint32_t addr, uint32_t size, uint32_t my_perm, uint32_t other_perm, uint32_t *out);
enum { CTR_MEMBLOCK_MAP_HOST_ERROR = 1, CTR_MEMBLOCK_MAP_ROLLBACK_ERROR = 2 };
uint32_t ctr_memblock_map(ctr_memblock *b, uint32_t addr, uint32_t perm);
uint32_t ctr_memblock_unmap(ctr_memblock *b, uint32_t addr);
/** @brief The host bytes of a kernel-allocated block as the process sees them now (NULL for a block on guest memory). */
uint8_t *ctr_memblock_host(ctr_memblock *b);
bool ctr_memblock_write(ctr_memblock *b, uint32_t offset, const void *data, uint32_t size);
/** @} */

/** @name Objects and handles (kobj.c). */
/** @{ */
/** @brief A new object of size bytes (zeroed, one reference). */
void *ctr_obj_new(ctr_kind kind, size_t size);
void ctr_obj_ref(ctr_obj *o);
void ctr_obj_unref(ctr_obj *o);
void ctr_release_wait_refs(ctr_thread *t);
bool ctr_release_handles(void);
/** @brief Puts o in the handle table (adds a reference); the handle in *out. */
uint32_t ctr_handle_add(ctr_obj *o, uint32_t *out);
/** @brief The object of handle h (pseudo handles of t), NULL when it names none. */
ctr_obj *ctr_handle_get(ctr_thread *t, uint32_t h);
/** @brief The object of kind of handle h, NULL when it names none or another kind. */
void *ctr_handle_kind(ctr_thread *t, uint32_t h, ctr_kind kind);
/** @brief Closes h. */
uint32_t ctr_handle_close(uint32_t h);
/** @brief Whether o is ready for t to take, and takes it (a mutex, a semaphore count, a one-shot event). */
bool ctr_obj_ready(const ctr_obj *o, const ctr_thread *t);
void ctr_obj_acquire(ctr_obj *o, ctr_thread *t);
void ctr_mutex_release(ctr_mutex *m);
void ctr_mutex_priorities(void);
void ctr_mutex_release_owned(ctr_thread *t);
/** @brief o became ready: satisfies the waits it ends, in priority order. */
void ctr_obj_signaled(ctr_obj *o);
/** @brief Names a kind for reports. */
const char *ctr_kind_name(ctr_kind k);
/** @} */

/** @name Threads and the run token (kthread.c). */
/** @{ */
/** @brief Creates the main thread or a thread of the program; the thread starts when the process starts. */
uint32_t ctr_thread_create(uint32_t entry, uint32_t arg, uint32_t stack, int32_t prio, int32_t core, ctr_thread **out);
/** @brief Starts the main thread at entry with priority prio and waits for the process to end; its code in *code. Returns 0 or -1. */
int ctr_run_main(uint32_t entry, int32_t prio, uint32_t *code);
/** @brief Starts t's host thread. */
int ctr_thread_start(ctr_thread *t);
/** @brief t waits on its wait (wobj or warb) until it is satisfied or deadline (host ns, 0: none) passes. */
void ctr_block(ctr_thread *t, uint64_t deadline);
bool ctr_external_wait(ctr_thread *t, void (*wait)(void *), void *arg);
/** @brief t's wait is satisfied with result and index: it becomes ready. */
void ctr_wake(ctr_thread *t, uint32_t result, int32_t index);
/** @brief The holder of a core gives it up to a better thread when there is one (an SVC's end). */
void ctr_resched_point(ctr_thread *t);
/** @brief svcSleepThread. */
void ctr_sleep(ctr_thread *t, int64_t ns);
/** @brief t ends (svcExitThread): wakes its waiters, gives up its core. */
void ctr_thread_exit(ctr_thread *t);
/** @brief The process ends with code: every thread stops. Called with the lock held. */
void ctr_process_exit(uint32_t code);
/** @brief Parks the calling host thread for good (the process is ending). Called with the lock held. */
_Noreturn void ctr_park(void);
/** @brief Host ns at the deadline ns after now (ns < 0: none, 0). */
uint64_t ctr_deadline(int64_t ns);
/** @brief Guest ticks since boot. */
uint64_t ctr_ticks(void);
/** @brief Sets the kernel to a new process's state (one per run) and installs the preemption hook. */
void ctr_process_init(void);
void ctr_process_init_new_prod(void);
void ctr_process_init_new_dev1(void);
/** @brief Starts the timer thread. */
int ctr_timers_start(void);
void ctr_timer_expire(ctr_event *e, uint64_t now);
/** @brief A timer's schedule changed. */
void ctr_timers_kick(void);
/** @} */

/** @name IPC (ipc.c). */
/** @{ */
/** @brief The command buffer of thread t. */
static inline uint32_t ctr_cmdbuf(const ctr_thread *t) { return t->tls + CTR_CMDBUF; }
/** @brief Disconnects a guest session endpoint when its last handle or owning reference goes away. */
bool ctr_guest_session_disconnect(ctr_obj *o);
/** @brief Closes a server port without closing accepted sessions. */
void ctr_guest_port_close(ctr_obj *o);
uint32_t ctr_guest_port_create(const char name[9], uint32_t limit, uint32_t *server, uint32_t *client);
uint32_t ctr_guest_port_connect(ctr_guest_port *port, uint32_t *handle);
void ctr_srv_ports_wake(void);
void ctr_srv_ports_close(void);
/** @brief svcSendSyncRequest on session s from t. Returns RL_OK or RL_PENDING (a stop). */
int ctr_ipc_request(rl_ctx *c, ctr_thread *t, ctr_session *s, uint32_t *result);
/** @brief A new client session to service. */
ctr_session *ctr_session_new(const ctr_service *service);
/** @brief The parts of a command header. */
static inline uint32_t ctr_ipc_id(uint32_t h) { return h >> 16; }
static inline uint32_t ctr_ipc_normal(uint32_t h) { return (h >> 6) & 0x3Fu; }
static inline uint32_t ctr_ipc_translate(uint32_t h) { return h & 0x3Fu; }
static inline uint32_t ctr_ipc_header(uint32_t id, uint32_t normal, uint32_t translate)
{
    return id << 16 | (normal & 0x3Fu) << 6 | (translate & 0x3Fu);
}
/** @brief A parsed request: the translate descriptors after the normal words. */
typedef struct ctr_ipc_req {
    uint32_t id;
    uint32_t normal;
    uint32_t translate;
    /** @brief Handles the client sent (objects referenced), and how many. */
    ctr_obj *handles[16];
    uint32_t handle_count;
    /** @brief The client's process id, when it asked for it (calling PID). */
    bool has_pid;
    /** @brief Static buffers sent: index, guest address, size. */
    struct { uint32_t index, addr, size; } statics[16];
    uint32_t static_count;
    /** @brief Mapped buffers: guest address, size, access (CTR_PERM_R/W). */
    struct { uint32_t addr, size, perm; } mapped[16];
    uint32_t mapped_count;
} ctr_ipc_req;
/**
 * @brief Parses the request in cmd (the command buffer's words): its translate descriptors, taking the handles they
 * copy or move from t's table. Returns CTR_OK or the kernel's error for a bad descriptor (in *why a description).
 */
uint32_t ctr_ipc_parse(ctr_thread *t, uint32_t *cmd, ctr_ipc_req *r, const char **why);
/** @brief Drops the handles a parsed request holds. */
void ctr_ipc_req_free(ctr_ipc_req *r);
/** @brief Builds a reply in cmd: header with normal words already in place, then handles to give the client (move). */
void ctr_ipc_reply(uint32_t *cmd, uint32_t id, uint32_t normal, ctr_obj *const *move, uint32_t move_count);
/** @brief Writes data into the client's receive static buffer index (TLS + 0x180), false when it has none that fits. */
bool ctr_ipc_static_out(ctr_thread *t, uint32_t index, const void *data, uint32_t size, uint32_t *addr);
/** @brief Stops the program for a command service s does not implement. Returns nonzero. */
int ctr_ipc_unknown(rl_ctx *c, ctr_session *s, uint32_t header);
/** @} */

/** @name srv: (srv.c). */
/** @{ */
/** @brief The srv: port's service. */
extern const ctr_service ctr_srv_port;
/** @brief The service called name in the process's list, NULL when none. */
const ctr_service *ctr_service_find(const char *name);
/** @} */

/** @name SVCs (svc.c). */
/** @{ */
/** @brief The name of SVC n, or NULL. */
const char *ctr_svc_name(uint32_t n);
/** @} */

/** @name Services (services.c). */
/** @{ */
/** @brief Gives the process the runtime's service list. */
void ctr_services_install(void);
/** @} */

#endif
