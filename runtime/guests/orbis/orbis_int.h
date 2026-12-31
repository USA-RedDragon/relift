/**
 * @file orbis_int.h
 * @brief What the files of the orbis layer share: the thread object, the
 * errno convention of the libkernel POSIX wrappers (-1 with errno from
 * __error) and the helpers every HLE function uses to read its arguments.
 */
#ifndef RELIFT_ORBIS_INT_H
#define RELIFT_ORBIS_INT_H

#include "orbis.h"

#include <relift/net.h>
#include <relift/x64/native.h>

#include <pthread.h>
#include <string.h>

/** @brief The value a failing POSIX wrapper returns after it set errno. */
#define RL_ORBIS_FAIL ((uint64_t)-1)

/** @brief Prefer exact guest addresses, falling back to the lifted space before loading any segments. */
int rl_orbis_init_space(const char *app0, bool direct);
int rl_orbis_init_ps5_space(const char *app0, bool direct, size_t imports);
bool rl_orbis_ps5_space(void);

/** @brief Whether the active program uses the PS5 HLE profile. */
bool rl_orbis_is_ps5(void);

/** Adds private context before the bounded argument dump without changing the public stop. */
_Noreturn void rl_orbis_stop_import_args_detail(const uint64_t args[6], const char *kind, const char *name,
                                                 const char *reason, const char *context);

/** Mounts the SCE read-only app0 view, independently of legacy POSIX resolution. */
void rl_orbis_sce_fs_mount(const char *app0);
/** Installs a host descriptor and optional owned state, or returns -1. */
int rl_orbis_fd_install(int host, bool sce_writable, void *data, void (*drop)(void *));
int rl_orbis_fd_install_flags(int host, bool sce_writable, bool cloexec, void *data, void (*drop)(void *));
int rl_orbis_fd_install_socket(rl_net_sock *socket);
int64_t rl_orbis_fd_visit_socket(int fd, int64_t (*visit)(rl_net_sock *, void *), void *arg);
const char *rl_orbis_sys_socket(const rl_orbis_call *k, int64_t *result);
const char *rl_orbis_sys_bind(const rl_orbis_call *k, int64_t *result);
int64_t rl_orbis_sys_getsockname(const rl_orbis_call *k);
int64_t rl_orbis_sys_dup(rl_orbis_call *k, bool fixed);
const char *rl_orbis_sys_pipe2(const rl_orbis_call *k, int64_t *result);
const char *rl_orbis_sys_socketpair(const rl_orbis_call *k, int64_t *result);
bool rl_orbis_fd_is_local_stream(int fd);

enum { RL_ORBIS_PIPE_READ = 1, RL_ORBIS_PIPE_WRITE = 2, RL_ORBIS_PIPE_EOF = 4 };
typedef struct rl_orbis_pipe_watch {
    struct rl_orbis_pipe_watch *next;
    void (*notify)(void *);
    void *userdata;
    const void *endpoint;
} rl_orbis_pipe_watch;
void *rl_orbis_pipe_pin(int fd);
void rl_orbis_pipe_put(void *end);
unsigned rl_orbis_pipe_ready(const void *end);
unsigned rl_orbis_pipe_waiters(int fd);
unsigned rl_orbis_pipe_readiness_waiters(void);
void rl_orbis_pipe_watch_set(rl_orbis_pipe_watch *watch, bool enable);
int64_t rl_orbis_sys_ksem(rl_orbis_call *k, uint32_t nr);
unsigned rl_orbis_ksem_waiters(int fd);
typedef struct rl_orbis_ksem_stat {
    uint32_t uid, gid;
    uint16_t mode;
    int64_t access[2], change[2], birth[2];
} rl_orbis_ksem_stat;
bool rl_orbis_ksem_stat_snapshot(int fd, rl_orbis_ksem_stat *out);
unsigned rl_orbis_creation_mode(unsigned mode);
void rl_orbis_proc_file_identity(uint32_t *uid, uint32_t *gid, uint16_t *mode);
int64_t rl_orbis_sys_fcntl(rl_orbis_call *k);
/** Visits a descriptor under its table lock. The callback must not reenter the table. */
int64_t rl_orbis_fd_visit(int fd, const char *api, int64_t (*visit)(int, void *, void *), void *arg);
/** Takes a private reference to the current descriptor; caller closes it. */
int rl_orbis_fd_dup(int fd, const char *api);
int64_t rl_orbis_sys_gettimeofday(rl_orbis_call *k);
int64_t rl_orbis_sys_pread(rl_orbis_call *k);
int64_t rl_orbis_sys_transfer(rl_orbis_call *k, bool output, bool vector, bool positional);
int64_t rl_orbis_sys_lseek(rl_orbis_call *k);
int64_t rl_orbis_sys_ftruncate(rl_orbis_call *k);
int64_t rl_orbis_sys_mutate_directory(rl_orbis_call *k, bool remove_dir);
int64_t rl_orbis_sys_mutate_file(rl_orbis_call *k, bool rename);
int64_t rl_orbis_sys_open(rl_orbis_call *k);
int64_t rl_orbis_sys_stat(rl_orbis_call *k);
const char *rl_orbis_sys_utimes(rl_orbis_call *k, int64_t *result);
int64_t rl_orbis_sys_fstat(rl_orbis_call *k);
/** Releases a guest descriptor, returning a FreeBSD errno or zero. */
int rl_orbis_fd_close(int fd);
int rl_orbis_fd_limit(void);
int rl_orbis_fd_sync(int fd);
int64_t rl_orbis_sys_poll(rl_orbis_call *k, bool ppoll);
int64_t rl_orbis_sys_select(rl_orbis_call *k, bool pselect);

/** @brief Sets errno and gives the value of a failed POSIX wrapper. */
uint64_t rl_orbis_fail(int e);
/** @brief Sets errno from a host errno value and gives the failed wrapper's value. */
uint64_t rl_orbis_fail_host(int host_errno);
/** @brief The FreeBSD errno of a host errno value. */
int rl_orbis_errno_from_host(int host_errno);

/** @brief Encodes a guest FreeBSD errno without setting guest POSIX errno. */
static inline uint32_t rl_orbis_sce_error(int e) { return e ? 0x80020000u | (uint32_t)e : 0; }

/** @brief Creates an explicitly initialized guest condition variable. */
int rl_orbis_cond_init(uint64_t addr);
int rl_orbis_rwlock_init(uint64_t addr);
int rl_orbis_rwlock_destroy(uint64_t addr);
int rl_orbis_rwlock_try(uint64_t addr, bool write);
int rl_orbis_rwlock_timedlock(uint64_t addr, bool write, uint32_t us);
int rl_orbis_mutex_timedlock(uint64_t addr, uint32_t us);
/** @brief Waits on a condition variable for a relative number of microseconds. */
int rl_orbis_cond_timedwait(rl_orbis_call *k);
/** @brief The maximum guest thread name storage including NUL. */
enum { RL_ORBIS_THREAD_NAME = 32 };
/** @brief Guest thread scheduler parameters, kept independently of host policy. */
typedef struct rl_orbis_sched {
    int32_t priority;
    uint32_t policy;
    uint64_t affinity;
} rl_orbis_sched;

/** @brief Priority numbers decrease with priority. */
enum { RL_ORBIS_PRIO_MIN = 256, RL_ORBIS_PRIO_MAX = 767, RL_ORBIS_PRIO_DEFAULT = 700, RL_ORBIS_SCHED_FIFO = 1, RL_ORBIS_SCHED_INHERIT = 4 };
#define RL_ORBIS_CPUMASK ((UINT64_C(1) << RL_ORBIS_CPUS) - 1)

/** @brief Snapshot of the thread attributes observable by the guest. */
typedef struct rl_orbis_thread_attrs {
    rl_orbis_sched sched;
    uint64_t stack_addr, stack_size, guard_size;
    uint32_t inherit, detached;
} rl_orbis_thread_attrs;

/** @brief Launches a lifted routine on a new guest thread. */
int rl_orbis_thread_spawn(rl_orbis_call *k, rl_orbis_thread_attrs attrs, const char *name);
uint64_t rl_orbis_stack_alloc_guarded(uint64_t size, uint64_t guard);
void rl_orbis_stack_free_guarded(uint64_t base, uint64_t size, uint64_t guard);
/** @brief Takes a snapshot while the target handle still refers to a live thread. */
int rl_orbis_thread_attrs_get(uint64_t handle, rl_orbis_thread_attrs *out);
/** @brief Reads scheduler parameters by guest thread handle. */
int rl_orbis_thread_sched_get(uint64_t handle, rl_orbis_sched *out);
/** @brief Updates guest priority and attempts a host priority hint. */
int rl_orbis_thread_sched_setprio(uint64_t handle, int32_t priority);
int rl_orbis_thread_sched_set(uint64_t handle, uint32_t policy, int32_t priority);
/** @brief Updates a guest-visible affinity mask without pinning the host. */
int rl_orbis_thread_sched_setaffinity(uint64_t handle, uint64_t mask);
/** @brief Copies a live thread's guest name to addr. */
int rl_orbis_thread_getname(uint64_t handle, uint64_t addr);
int64_t rl_orbis_sys_clock_getcpuclockid2(rl_orbis_call *k);
int64_t rl_orbis_sys_clock(rl_orbis_call *k, bool resolution);
int64_t rl_orbis_nanosleep_request(rl_orbis_call *k, const int64_t req[2]);
int64_t rl_orbis_sys_nanosleep(rl_orbis_call *k);
/** @brief Stores the caller's FreeBSD LP64 guest thread ID. */
int64_t rl_orbis_sys_thr_self(rl_orbis_call *k);
int64_t rl_orbis_sys_thr_new(const rl_orbis_call *k);
int rl_orbis_sys_thr_exit(rl_orbis_call *k);
int64_t rl_orbis_sys_umtx(const rl_orbis_call *k);
void rl_orbis_word_wake(uint64_t addr, int count);
/** @brief Captures the process clock baselines for a new guest launch. */
void rl_orbis_time_reset(void);
uint64_t rl_orbis_elapsed_us(void);
void rl_orbis_json_reset(void);
void rl_orbis_mspace_reset(void);
void rl_orbis_timers_reset(void);
void rl_orbis_timer_alarm(unsigned id);
void rl_orbis_timer_cancel(unsigned id);
bool rl_orbis_timer_waiting(unsigned id);
void rl_orbis_timer_signal_deliver(rl_ctx *c);
const char *rl_orbis_sys_timer(const rl_orbis_call *k, uint32_t nr, int64_t *result);
void rl_orbis_process_set_args(int argc, uint64_t argv);
void rl_orbis_proc_reset(void);
bool rl_orbis_proc_sched(bool caller, rl_orbis_sched *out);
int rl_orbis_proc_setprio(bool caller, int32_t priority);
const char *rl_orbis_proc_syscall(rl_orbis_call *k, uint32_t nr, int64_t *result);

/** @brief Keys a process holds. */
#define RL_ORBIS_KEYS 256u

/** @brief One guest thread: a host thread over the one guest space. */
struct rl_orbis_thread {
    /** @brief The runtime thread (context, dispatch view, host thread). */
    struct rl_thread *rt;
    /** @brief Its context. */
    rl_ctx *ctx;
    /** @brief Its kernel block: TLS, thread control block and errno. */
    uint64_t block, block_len;
    uint32_t guest_tid;
    uint64_t submit_generation;
    const char *last_import, *wait_kind;
    uint64_t wait_since, wait_object;
    unsigned wait_version;
    /** @brief The thread pointer FS addresses (the control block's self pointer). */
    uint64_t tp;
    const rl_orbis_tls_template *tls_templates;
    /** @brief Its stack. */
    uint64_t stack, stack_len, stack_guard;
    /** @brief The routine and argument pthread_create got. */
    uint64_t start, arg;
    /** @brief What the routine returned. */
    uint64_t result;
    /** @brief Whether it ended, was detached, or is the main thread. */
    bool finished, detached, is_main, spawned, joining, raw_thread, raw_exiting;
    /** @brief Name supplied when the thread was created. */
    char name[RL_ORBIS_THREAD_NAME];
    /** @brief Scheduler parameters visible to the guest. */
    rl_orbis_sched sched;
    uint32_t inherit;
    /** @brief The blocked signals and the raised ones held back (bit n - 1 of 128). */
    uint32_t mask[4], pending[4], pending_lwp[4];
    bool self_wake, peer_wake, alt_enabled;
    uint64_t alt_sp, alt_size, signal_context, retry_pc, retry_address;
    unsigned signal_depth, retry_signal;
    uint64_t handler_top, handler_bottom;
    struct rl_orbis_thread *image_next;
    void (*signal_wake)(void *);
    void *signal_wake_arg;
    /** @brief Values of pthread keys. */
    struct { uint64_t value, generation; } keys[RL_ORBIS_KEYS];
    /** @brief The next thread of the process. */
    struct rl_orbis_thread *next;
};

size_t rl_orbis_thread_report(char *buf, size_t capacity);
void rl_orbis_wait_begin(const char *kind, uint64_t object);
void rl_orbis_wait_end(void);
void rl_orbis_sleep(uint64_t duration, uint64_t object);
_Noreturn void rl_orbis_native_fault(const rl_ctx *c, const rl_x64_image_stop *stop);

/** @brief The offset in the control block of the self pointer, the stack canary and the errno word. */
enum { RL_ORBIS_TCB_SELF = 0x0, RL_ORBIS_TCB_SELF2 = 0x10, RL_ORBIS_TCB_CANARY = 0x28, RL_ORBIS_TCB_ERRNO = 0x800, RL_ORBIS_TCB_SIZE = 0x1000 };

enum { RL_ORBIS_TCB_NET_ERRNO = RL_ORBIS_TCB_ERRNO + sizeof(uint32_t) };

/** @brief Allocates a thread's kernel block with its TLS and control block; false when out of memory. */
bool rl_orbis_thread_block(rl_orbis_thread *t);
/** @brief Makes the main thread object over a runtime thread. */
rl_orbis_thread *rl_orbis_thread_main(struct rl_thread *rt, uint64_t stack_size);
/** @brief Whether the context has a pending record (the guest left). */
bool rl_orbis_pending(const rl_ctx *c);

/** @brief The main thread's stack size when the program gives none. */
#define RL_ORBIS_MAIN_STACK (8ull << 20)
/** @brief Reads the FreeBSD sigset of a guest address into four words. */
bool rl_orbis_read_sigset(uint64_t addr, uint32_t out[4]);
/** @brief Queries or changes the caller's BSD signal mask (raw trap). */
int64_t rl_orbis_sys_sigprocmask(rl_orbis_call *k);
int64_t rl_orbis_sys_sigaltstack(rl_orbis_call *k);
typedef struct {
    unsigned sig, code, trap;
    uint64_t address, error;
} rl_orbis_fault;
bool rl_orbis_signal_fault(rl_ctx *c, const rl_orbis_fault *fault);
int64_t rl_orbis_sys_sigsuspend(rl_orbis_call *k);
const char *rl_orbis_sys_sigwait(rl_orbis_call *k, uint32_t nr, int64_t *result);
int64_t rl_orbis_sys_thr_suspend(rl_orbis_call *k);
int64_t rl_orbis_sys_thr_wake(uint64_t id);
void rl_orbis_thread_wake_token(rl_orbis_thread *t, bool self);
/** @brief Applies or queries a raw BSD signal action; returns the reason for a named stop when unsupported. */
const char *rl_orbis_sys_sigaction(rl_orbis_call *k, int64_t *result);
/** @brief Returns the mask of signals pending for the caller (raw trap). */
int64_t rl_orbis_sys_sigpending(rl_orbis_call *k);
const char *rl_orbis_process_signal(rl_orbis_call *k, unsigned sig);
rl_orbis_thread *rl_orbis_threads_lock(void);
void rl_orbis_threads_unlock(void);
int rl_orbis_signal_post(rl_orbis_thread *t, int32_t sig, bool peer);
bool rl_orbis_guest_thread_live(uint64_t id);
int64_t rl_orbis_sys_thr_set_name(const rl_orbis_call *k);
enum { RL_ORBIS_PROC_PID = 1, RL_ORBIS_PROC_UID = 1000 };
const char *rl_orbis_thr_kill2(rl_ctx *c, uint64_t id, int32_t sig, int64_t *result);
int64_t rl_orbis_signal_peers(int32_t sig);
int64_t rl_orbis_signal_thread(uint64_t id, int32_t sig);
bool rl_orbis_signal_image_watch(void (*wake)(void *), void *arg);
bool rl_orbis_signal_take(rl_orbis_call *k);
void rl_orbis_signal_watch(void (*wake)(void *), void *arg);
bool rl_orbis_signal_sleep(rl_orbis_call *k, uint64_t duration, uint64_t *remaining);
enum { RL_ORBIS_WAIT_RESTART = 1 };
/** Probes under the signal lock; release object references before dispatching a restart handler. */
int64_t rl_orbis_wait_event(rl_orbis_call *k, bool (*probe)(void *, int64_t *, int64_t *), void *arg);
void rl_orbis_wake_event(void);
void rl_orbis_signal_finish(rl_orbis_call *k);
/** @brief The text of s, or "unknown" for NULL (reports). */
const char *rl_orbis_or_unknown(const char *s);

/** @brief Stops a selected import, with bounded readable argument records in the local stop file only. */
_Noreturn void rl_orbis_stop_import_args(const uint64_t args[6], const char *kind, const char *name, const char *reason);
void rl_orbis_thread_dtor_not_run(void);
void rl_orbis_run_thread_dtor(rl_ctx *c);
int32_t rl_orbis_module_handle(uint64_t addr);
_Noreturn void rl_orbis_stop_private(const char *kind, const char *summary, const char *detail);
/** @brief The imports bound. */
size_t rl_orbis_import_count(void);
/** @brief Whether a whole guest range has the requested access permissions. */
bool rl_orbis_apr_uncommitted_prt(uint64_t addr, uint64_t len);
bool rl_orbis_guest_accessible(uint64_t addr, size_t n, uint32_t perm);
bool rl_orbis_image_entry(uint64_t addr);
bool rl_orbis_local_control(const char *name);
bool rl_orbis_local_prim_topology(uint32_t topology, uint32_t *output);
bool rl_orbis_local_fetch(uint64_t addr);
bool rl_orbis_agc_acquire_range(uint64_t addr, uint64_t bytes);
void rl_orbis_stop_graphics_query(const char *name, const uint64_t args[6]);
bool rl_orbis_import_stack_read(const rl_orbis_call *k, void *dst, size_t n);
const char *rl_orbis_compute_view_lock(uint64_t anchor, uint64_t *base, size_t *bytes);
bool rl_orbis_compute_view_writable_locked(uint64_t addr, size_t n);
bool rl_orbis_agc_accessible(uint64_t addr, size_t n, uint32_t perm);
bool rl_orbis_agc_read(uint64_t addr, void *dst, size_t n);
#if defined(__x86_64__) && defined(__linux__) && !defined(__ANDROID__)
/** @brief Read a 64 KiB tile against a private saved copy. On success either
 * equal is true and dst is untouched, or dst contains the complete read. */
bool rl_orbis_agc_read_tile(uint64_t addr, uint8_t *dst, const uint8_t *saved, bool *equal);
#endif
bool rl_orbis_agc_write(uint64_t addr, const void *src, size_t n);
bool rl_orbis_draw_write_lock(uint64_t addr, size_t n);
bool rl_orbis_compute_view_readable_locked(uint64_t addr, size_t n);
bool rl_orbis_compute_view_read_locked(uint64_t addr, void *dst, size_t n);
bool rl_orbis_compute_view_write_locked(uint64_t addr, const void *src, size_t n);
/** @brief Validate a page under the live view lock; never mix image and device mappings. */
const char *rl_orbis_compute_page(uint64_t anchor, uint64_t page, uint32_t *writable);
const char *rl_orbis_compute_page_run_locked(const rl_vm_block *first, uint64_t page, uint64_t *run_end,
                                             uint32_t *writable);
/** @brief Under the live view lock, return NULL if the snapshot has no unsafe direct aliases. */
const char *rl_orbis_compute_view_aliases_locked(uint64_t addr, size_t bytes);
void rl_orbis_compute_view_unlock(void);
const char *rl_orbis_compute_publish(uint64_t addr, const uint8_t *before, const uint8_t *after, size_t n, bool locked);
const char *rl_orbis_draw_publish(uint64_t addr, const uint8_t *before, const uint8_t *after, size_t n, bool locked);
void rl_orbis_apr_mount_files(const char *app0);
#define RL_AMM_START UINT64_C(0x80000000000)
#define RL_AMM_END UINT64_C(0x88000000000)
enum { RL_PRT_MAX = 1024 };
#define RL_PRT_UNMAP UINT32_MAX
typedef struct rl_prt_op {
    uint64_t addr, len;
    uint32_t type, prot;
} rl_prt_op;
typedef struct rl_prt_output { uint64_t addr, value; unsigned size; } rl_prt_output;
bool rl_orbis_prt_transaction(const rl_prt_op *ops, unsigned count, const rl_prt_output *outputs, unsigned n);
bool rl_orbis_queue_label(uint64_t addr, void *dst, const void *src, size_t n);
/** @brief Accepted worker ACBs through completion or cancellation. Zero does
 * not exclude a concurrent submission, descriptor access or inline work.
 */
unsigned rl_orbis_acb_outstanding(void);
bool rl_orbis_queue_cancelled(void);
void rl_orbis_queue_shutdown(void);
int rl_orbis_prt_gpu(uint64_t addr, size_t size, void *dst, const void *src);
bool rl_orbis_prt_apply(const rl_prt_op *ops, unsigned count);
void rl_orbis_prt_reset(void);
int rl_orbis_amm_give(uint64_t hi, uint64_t size, uint64_t align, uint64_t out);
bool rl_orbis_apr_file_known(uint32_t id);
const char *rl_orbis_apr_read_file(uint32_t id, uint64_t dst, uint64_t len, uint64_t offset);
/** @brief Validates and registers the program's static TLS templates before thread allocation. */
bool rl_orbis_configure_tls(const rl_orbis_program *p);
_Noreturn void rl_orbis_stop_interpolants(const uint64_t a[6], const char *name);
void rl_orbis_defaults_reset(void);
void rl_orbis_check_defaults_guard(uint64_t addr);
/** @brief Whether the whole range is backed by private, non-aliasing guest pages. */
bool rl_orbis_guest_private(uint64_t addr, size_t n);
/** @brief Discards process-local dialog initialization state. */
void rl_orbis_dialogs_reset(void);
void rl_orbis_save_data_reset(void);
enum { RL_ORBIS_SAVE_LIST_MAX = 128 };
int rl_orbis_save_directory_list(char (*names)[32]);
struct rl_save_mount;
int rl_orbis_save_memory_open(uint32_t user, uint32_t slot, bool create, struct rl_save_mount **out, char title[10]);
void rl_orbis_ime_reset(void);

/** @brief Closes the process's legacy audio output streams. */
void rl_orbis_audio_out_reset(void);
void rl_orbis_voice_reset(void);
void rl_orbis_share_reset(void);
void rl_orbis_startup_services_reset(void);
void rl_orbis_acm_reset(void);
void rl_orbis_ajm_reset(void);
void rl_orbis_ajm_ps4_reset(void);
uint64_t rl_orbis_ajm_ps4(rl_orbis_call *k, const char *name);
void rl_orbis_cxx_reset(void);

/** @brief Discards player records when the guest process is finished. */
void rl_orbis_avplayer_reset(void);
void rl_orbis_offline_web_reset(void);
void rl_orbis_net_pool_reset(void);
bool rl_orbis_net_pool_live(uint32_t id);
void rl_orbis_sysmodule_reset(void);
void rl_orbis_coredump_reset(void);

/** @brief Retires private kernel synchronization objects and wakes parked waiters. */
void rl_orbis_kernel_sync_reset(void);
/** @brief Frees the current guest's virtual mapping names. */
void rl_orbis_flex_names_reset(void);

enum { RL_ORBIS_VQUERY_SIZE = 72, RL_ORBIS_FLEX_NAME_SIZE = 32, RL_ORBIS_QUERY_RESERVED = -2 };
int rl_orbis_reserve_range(uint64_t out, uint64_t len, bool fixed, bool no_overwrite, uint64_t align);
int rl_orbis_flex_map(uint64_t out, uint64_t len, uint32_t prot, bool fixed, bool no_overwrite, const char *name);
int rl_orbis_set_memory_parameters(uint64_t flexible_bytes, bool extended);
uint64_t rl_orbis_memory_budget(uint64_t flexible_bytes, bool extended);
uint64_t rl_orbis_direct_pool(void);
enum { RL_ORBIS_DIRECT_CACHED = 11, RL_ORBIS_DIRECT_CACHED_SHARED = 12 };
enum { RL_ORBIS_AMPR_READ = 0x40, RL_ORBIS_AMPR_WRITE = 0x80 };
enum { RL_ORBIS_DEVICE_PROT = RL_ORBIS_PROT_GPU_READ | RL_ORBIS_PROT_GPU_WRITE | RL_ORBIS_AMPR_READ | RL_ORBIS_AMPR_WRITE };
enum { RL_ORBIS_DIRECT_NO_OVERWRITE = 0x80, RL_ORBIS_DIRECT_NO_COALESCE = 0x400000 };
int rl_orbis_direct_allocate(uint64_t lo, uint64_t hi, uint64_t size, uint64_t align, uint32_t type, uint64_t out);
bool rl_orbis_direct_view_info(uint64_t addr, uint32_t *type, uint32_t *protection);

typedef struct rl_orbis_direct_run {
    uint64_t addr, size, lifetime, offset, view;
    uint32_t perm, protection;
    bool gpu_only;
} rl_orbis_direct_run;

typedef enum rl_orbis_direct_result {
    RL_DIRECT_OK, RL_DIRECT_RANGE, RL_DIRECT_NOT_DIRECT, RL_DIRECT_AMM, RL_DIRECT_NO_ID,
    RL_DIRECT_INCONSISTENT, RL_DIRECT_CAPACITY, RL_DIRECT_NO_MEMORY,
    RL_DIRECT_BUSY, RL_DIRECT_CPU, RL_DIRECT_RIGHTS, RL_DIRECT_ALIAS, RL_DIRECT_FRAGMENTED, RL_DIRECT_OBSERVER,
    RL_DIRECT_UNMAPPED
} rl_orbis_direct_result;

typedef struct rl_orbis_ps_read_span {
    uint64_t lifetime, view, offset, bytes;
} rl_orbis_ps_read_span;

/** @brief Check one dword-aligned pixel read with the VM lock held. Only OK updates out.
 * Offset is allocation-relative. Metadata only: no pin, content ownership or validity after unlock.
 */
rl_orbis_direct_result rl_orbis_ps_read_span_locked(uint64_t va, size_t bytes, rl_orbis_ps_read_span *out);

/** @brief Snapshot every VA mapping the requested backing bytes, including the request itself, in VA order.
 * Offsets are relative to allocation lifetime. Retain both VM permissions and stored protection bits.
 * Only OK makes runs valid. No pin, content version, permission grant or guarantee after unlock.
 */
rl_orbis_direct_result rl_orbis_direct_identity(uint64_t addr, uint64_t size, rl_orbis_direct_run *runs,
                                                size_t capacity, size_t *count);

/** @brief Pin the topology of one contiguous, isolated GPU-only backing span. No content ownership.
 * Only OK returns a token and valid runs. Call unpin on completion or cancellation after all users drain.
 * A conflicting mapper requests closure and waits without the VM lock. Never mutate the span while holding its pin.
 */
rl_orbis_direct_result rl_orbis_direct_pin(uint64_t addr, uint64_t size, rl_orbis_direct_run *runs,
                                          size_t capacity, size_t *count, uint64_t *token);
bool rl_orbis_direct_closing(uint64_t token);
bool rl_orbis_direct_unpin(uint64_t token);

const char *rl_orbis_dma_ranges(uint64_t src, uint64_t dst, size_t bytes, bool immediate);
enum { RL_ORBIS_DIRECT_HOST_PAGE = -1, RL_ORBIS_FIXED_RANGE = -3 };
int rl_orbis_direct_map(uint64_t out, uint64_t size, uint32_t prot, uint32_t flags, uint64_t offset, uint64_t align);
int rl_orbis_direct_map2_inferred(uint64_t out, uint64_t size, uint32_t prot, uint32_t flags, uint64_t offset, uint64_t align);
int rl_orbis_direct_map_gpu(uint64_t out, uint64_t offset);
int rl_orbis_direct_release(uint64_t offset, uint64_t size);
void rl_orbis_direct_reset(void);
/** @brief Dispatches raw BSD mapping operations; returns a named stop for unmodeled variants. */
const char *rl_orbis_sys_vm(rl_orbis_call *k, uint32_t nr, int64_t *result);
int rl_orbis_flex_protect(uint64_t addr, uint64_t len, uint32_t prot);
int rl_orbis_ps5_mprotect(uint64_t addr, uint64_t len, uint32_t prot, const char **kind, const char **reason);
bool rl_orbis_image_gpu_access(uint64_t addr, size_t size, uint32_t need);
void rl_orbis_set_image_headers(const rl_orbis_segment *headers, size_t count);
int rl_orbis_vquery(uint64_t addr, uint64_t out, const char **kind);
int rl_orbis_ps5_mtypeprotect(uint64_t addr, uint64_t len, uint8_t type, uint32_t prot, bool inferred, const char **reason);
int rl_orbis_flex_query_protection(uint64_t addr, uint64_t start, uint64_t end, uint64_t prot);

/** @brief Clears the process's offline network callback registrations. */
void rl_orbis_netctl_reset(void);
void rl_orbis_uds_reset(void);
void rl_orbis_np_callbacks_reset(void);
/** @brief Loads a locked local catalog from the pinned title. Caller owns the allocation. */
struct rl_orbis_trophy_catalog *rl_orbis_trophy_load(const char **reason);
void rl_orbis_system_service_reset(void);
void rl_orbis_app_content_reset(void);
void rl_orbis_playgo_reset(void);
_Noreturn void rl_orbis_stop_named_import(const char *name, const uint64_t args[6]);
bool rl_orbis_app_content_ready(void);
void rl_orbis_game_intent_reset(void);

#endif
