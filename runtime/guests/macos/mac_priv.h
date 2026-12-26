/**
 * @file mac_priv.h
 * @brief The macOS layer's own state and the calls between its files.
 */
#ifndef RL_MAC_PRIV_H
#define RL_MAC_PRIV_H

#if defined(RL_MAC_X64)
#include "x64.h"
#else
#include "arm64.h"
#endif
#include "core.h"
#include "macos.h"

#include <stdbool.h>
#include <stdint.h>

#if defined(RL_MAC_X64)
/*
 * The x86_64 layout, as an x86_64 process sees it on the Mac (runtime/tools/macos/x86cap.c): 4 KiB pages, the shared
 * cache at 0x7ff800000000 and the commpage at 0x7fffffe00000, both in the 64 GiB slot 0x7ff, with the program, dyld,
 * the heap and the stack in slot 0. The space is those two slots behind an address table (rl_vm_slots_init), so no
 * host has to reserve 47 bits.
 */
#define MAC_PAGE 0x1000ull
#define MAC_COMMPAGE 0x7fffffe00000ull
#define MAC_VA_BITS 47
/**
 * @brief The guest slots the space holds (rl_vm_slots_init): the program, dyld, heap and stack (0); libmalloc's nano
 * region, a fixed mapping at 0x600000000000 (0x600); the shared cache and commpage (0x7ff).
 */
#define MAC_SLOT_LO 0u
#define MAC_SLOT_NANO 0x600u
#define MAC_SLOT_HI 0x7ffu
#define MAC_STACK_TOP 0x30d000000ull
#define MAC_STACK_SIZE (8ull << 20)
#define MAC_HEAP_LO 0x310000000ull
#define MAC_HEAP_HI 0xf00000000ull
#else
/** @brief macOS's page on Apple silicon. */
#define MAC_PAGE 0x4000ull

/** @brief Where the commpage sits (the read-write one; the read-only copy is at MAC_COMMPAGE_RO). */
#define MAC_COMMPAGE 0xFFFFFC000ull

/**
 * @brief The address bits of a macOS process on Apple silicon (T0SZ 17), with top-byte ignore for data only; the
 * guest memory reservation stays 39 bits (MAC_RESERVE_BITS): everything the layer maps lies below 2^39.
 */
#define MAC_VA_BITS 47
#define MAC_RESERVE_BITS 39
#define MAC_COMMPAGE_RO 0xFFFFF4000ull

/** @brief The top of the main thread's stack and its size. */
#define MAC_STACK_TOP 0x170000000ull
#define MAC_STACK_SIZE (8ull << 20)

/** @brief The range anonymous memory is taken from: above the shared region. */
#define MAC_HEAP_LO 0x300000000ull
#define MAC_HEAP_HI 0x7000000000ull
#endif

/** @brief Guest file descriptors. */
#define MAC_FDS 10240

/** @brief What a descriptor's open file is, as xnu's DTYPE_*: a vnode, a pipe, a socket, a kqueue. */
enum { MAC_DTYPE_VNODE, MAC_DTYPE_PIPE, MAC_DTYPE_SOCKET, MAC_DTYPE_KQUEUE };

struct kq;

/** @brief A guest file descriptor: a host one, a file held in memory (the executable), or a kqueue (sys_b_kevent.c). */
typedef struct mac_fd {
    bool used;
    bool cloexec;
    uint8_t dtype;
    int host;
    const uint8_t *mem;
    uint64_t size;
    uint64_t off;
    bool shm;
    char path[512];
    struct kq *kq;
    struct mac_sock *sock;
} mac_fd;


typedef struct mac_sigframe {
    const rl_ctx *owner;
    uint64_t ucontext;
    uint64_t token;
    struct mac_sigframe *previous;
} mac_sigframe;

/** @brief The layer's state. */
typedef struct mac_state {
    rl_vm vm;
    const rl_macos_program *prog;
    uint64_t cache_base;
    uint64_t cache_size;
    uint64_t heap_next;
    mac_fd fds[MAC_FDS];
    mac_sigframe sigframe;
    uint32_t signal_mask;
} mac_state;

extern mac_state mac;

/**
 * @brief Where the Mac keeps the shared cache, and the file system id and inode its dynamic region names
 * (runtime/tools/macos/dynregion.c on Mac14,3, macOS 26.4.1): the guest path that opens and stats the host's copy, and
 * what fsgetpath answers.
 */
#if defined(RL_MAC_X64)
#define MAC_CACHE_GUEST_PATH "/System/Volumes/Preboot/Cryptexes/OS/System/Library/dyld/dyld_shared_cache_x86_64"
#else
#define MAC_CACHE_GUEST_PATH "/System/Volumes/Preboot/Cryptexes/OS/System/Library/dyld/dyld_shared_cache_arm64e"
#endif
#define MAC_CACHE_FSID 0x01000012ull
#if defined(RL_MAC_X64)
#define MAC_CACHE_INODE 0x141a6ull
#else
#define MAC_CACHE_INODE 0x14188ull
#endif

/** @brief The host path a guest path opens: the cache's guest path and its subcaches go to the host's copy. */
const char *mac_host_path(const char *guest, char *buf, size_t n);

/** @brief The guest descriptor fd, NULL when it is not open. */
mac_fd *mac_fd_of(uint64_t fd);

/** @brief The host directory descriptor a guest directory descriptor names, MH_CWD for AT_FDCWD; -1 when none. */
int mac_host_dir(int64_t dirfd);

/** @brief The *at calls, lchown, renameatx_np and preadv/pwritev (sys_b_at.c): -1 for a number it does not take. */
int mac_sys_b_at(uint32_t nr, const uint64_t a[8], uint64_t r[2]);

struct mac_worker;

/** @brief A guest thread's BSD state (sys_b_proc.c): its Mach thread object, cancellation flags (xnu's UT_* bits),
 * override identity, QoS class, the thread it waits for while it waits on an owned lock or a join, and, for a
 * workqueue thread, its worker (sys_b_workq.c). */
typedef struct mac_bthread {
    bool used;
    bool assumed;
    bool abort_pending;
    bool waits;
    uint32_t flags;
    uint32_t uid;
    uint32_t gid;
    uint32_t port;
    uint32_t qos;
    uint64_t object;
    uint64_t waits_for;
    struct mac_worker *worker;
} mac_bthread;

/** @brief The calling thread's record, made for the main thread (object 0) on first use. */
mac_bthread *mac_bthread_self(void);
/** @brief The record of the thread whose Mach thread object is object, or NULL. */
mac_bthread *mac_bthread_find(uint64_t object);
/** @brief A new record for thread object object, or NULL when the table is full. */
mac_bthread *mac_bthread_add(uint64_t object);
/** @brief Makes t the calling host thread's record. */
void mac_bthread_bind(mac_bthread *t);
/** @brief Frees t. */
void mac_bthread_remove(mac_bthread *t);
/** @brief Empties the table, as a new process has it. */
void mac_bthread_reset(void);
/** @brief Records that the thread whose object is object waits for the thread owner (the owner of a lock it waits on,
 * or the thread it joins), or with waits false that it waits for none. */
void mac_bthread_wait_for(uint64_t object, bool waits, uint64_t owner);
/**
 * @brief The scheduler priority of the thread whose object is object: its QoS class's, raised to the highest of the
 * threads that wait for it, directly or through a chain of owners at most 10 long, as xnu's turnstiles push (oracle
 * vsched7.c on Mac14,3, macOS 26.4.1).
 */
uint32_t mac_bthread_pri(uint64_t object);

/** @brief Identity, cancellation, memory level, thread time and clock discipline calls (sys_b_proc.c): 78 for a
 * number it does not take. */
int mac_sys_b_proc(uint32_t nr, const uint64_t a[8], uint64_t r[2]);

/** @brief bsdthread_register, bsdthread_create, bsdthread_terminate and thread_selfid (sys_b_thread.c): 78 for a
 * number it does not take; *pend set when the calling thread or the process ends. */
int mac_sys_b_thread(rl_ctx *c, uint32_t nr, const uint64_t a[8], uint64_t r[2], int *pend);

/** @brief Forgets the process's registration and threads, as a new process starts (sys_b_thread.c). */
void mac_thread_b_reset(void);

/** @brief Whether bsdthread_register ran; the workqueue thread start, TSD offset and pthread size it gave. */
bool mac_thread_b_registered(uint64_t *wqthread, uint32_t *tsd_offset, uint32_t *pthsize);

/** @brief Sets a new thread's context to start at pc with the six arguments a in the ISA's argument registers, stack
 * sp and TSD base tsd (TPIDRRO_EL0 or the GS base). */
void mac_thread_b_entry(rl_ctx *c, uint64_t pc, const uint64_t a[6], uint64_t sp, uint64_t tsd);

/** @brief Starts runtime thread rt (its context set, its port object and name from mac_thread_adopt, QoS class qos,
 * the workqueue's worker or NULL) on a host thread of its own at pc; 0 or the Darwin errno. */
int mac_thread_b_start(struct rl_thread *rt, uint64_t object, uint32_t port, uint64_t pc, uint32_t qos,
                       struct mac_worker *worker);

/** @brief workq_open, workq_kernreturn and bsdthread_ctl (sys_b_workq.c): 78 for a number it does not take; *pend set
 * when a worker parks (its run ends). */
int mac_sys_b_workq(rl_ctx *c, uint32_t nr, const uint64_t a[8], uint64_t r[2], int *pend);

/** @brief The worker of bt ended its run with WQOPS_THREAD_RETURN: waits for its next request (or its idle end) and
 * sets its context to enter the workqueue start again at *pc. False when bt is no parking worker. */
bool mac_workq_park(rl_ctx *c, mac_bthread *bt, uint64_t *pc);

/** @brief The worker of bt has ended: its slot is free for a new one. */
void mac_workq_gone(mac_bthread *bt);

/** @brief Forgets the workqueue, as a new process has none. */
void mac_workq_reset(void);

/** @brief How long a parked worker waits for a request before it ends (5 s, as xnu; tests shorten it). */
void mac_workq_set_idle_ns(int64_t ns);

/** @brief How many workers exist, running or parked (tests). */
uint32_t mac_workq_workers(void);

/** @brief The signals BSDTHREAD_CTL_WORKQ_ALLOW_SIGMASK let workers keep blocked across a park (tests). */
uint32_t mac_workq_allowed_sigmask(void);

/** @brief A kqueue's thread request (xnu's workq_threadreq_s for the workqueue's kqueue, one per QoS bucket, or for
 * a workloop): idle, posted to the workqueue, or bound to the worker serving it (its thread object). prio orders requests (1 to 6, 7 the
 * event manager); manager, overcommit and workloop say what kind of worker it wants. */
typedef struct mac_kreq {
    struct kq *q;
    struct mac_kreq *next;
    uint64_t thread;
    uint8_t bucket;
    uint8_t state;
    uint8_t prio;
    bool manager;
    bool overcommit;
    bool workloop;
} mac_kreq;

/** @brief Queues thread request r for a worker (sys_b_workq.c); mac_workq_redrive then serves it. False when the
 * workqueue is not open (no thread will come, as xnu drops the request). Takes only the workqueue's lock. */
bool mac_workq_post(mac_kreq *r);

/** @brief Hands queued requests to parked workers and makes workers for the rest; called with no lock held. */
void mac_workq_redrive(void);

/** @brief The thread request the calling worker is bound to, or NULL. */
mac_kreq *mac_workq_self_kreq(void);

/** @brief Binds request r to the worker (Mach thread object thread) starting with its pthread at self: writes the events it serves to the kevent
 * list below the pthread (and a workloop's id just below the list), sets the upcall flags it adds (KEVENT, WORKLOOP,
 * EVENT_MANAGER, OVERCOMMIT and the QoS) in *upcall; the event count. */
int64_t mac_kevent_bind(mac_kreq *r, uint64_t thread, uint64_t self, uint32_t *upcall);

/** @brief The worker bound to r returns (WQOPS_THREAD_KEVENT_RETURN or WORKLOOP_RETURN) with n changes at changes:
 * applies them, then fills the list below self with the events still to serve (*out, with *upcall as for a bind);
 * *out 0 means r was unbound. 0, or the errno the call returns to the worker. */
int mac_kevent_return(mac_kreq *r, uint64_t changes, int64_t n, uint64_t self, int64_t *out, uint32_t *upcall);

/** @brief Unbinds the workqueue kqueue request r from its worker (BSDTHREAD_CTL_SET_SELF with KEVENT_UNBIND). */
void mac_kevent_unbind(mac_kreq *r);

/** @brief Forgets every thread request as idle, as a new workqueue has none in flight (tests). */
void mac_kevent_workq_reset(void);

/** @brief kevent_id and kqueue_workloop_ctl (sys_b_kworkloop.c): 78 for a number it does not take. */
int mac_sys_b_kworkloop(rl_ctx *c, uint32_t nr, const uint64_t a[8], uint64_t r[2]);

/** @brief Waits until every thread bsdthread_create or the workqueue started has ended (the main thread returned). */
int mac_thread_main_wait(void);

/** @brief How many of those threads run now (tests). */
uint32_t mac_thread_b_live(void);

/** @brief A pthread_priority_t's QoS class, 1 (maintenance) to 6 (user interactive), 0 when it names none. */
uint32_t mac_pp_qos(uint64_t pp);

/** @brief Whether xnu takes pp as a QoS policy: a class and a relative priority from -15 to 0. */
bool mac_pp_policy_ok(uint64_t pp);

/** @brief ulock_wait, ulock_wait2 and ulock_wake (sys_b_ulock.c): 78 for a number it does not take. */
int mac_sys_b_ulock(uint32_t nr, const uint64_t a[8], uint64_t r[2]);

/** @brief How many threads wait on the ulock at addr (tests). */
uint32_t mac_ulock_waiters(uint64_t addr);

/** @brief The psynch mutex, condition variable and reader/writer lock calls 297 to 309 and 312 (sys_b_psynch.c): 78
 * for a number it does not take. */
int mac_sys_b_psynch(uint32_t nr, const uint64_t a[8], uint64_t r[2]);

/** @brief Ends the psynch condition wait of the thread whose Mach thread object is object with EINTR, as xnu's safe
 * abort of a thread marked for cancellation does (sys_b_psynch.c). */
void mac_psynch_abort(uint64_t object);

/** @brief kqueue, kevent, kevent64, kevent_qos and guarded_kqueue_np (sys_b_kevent.c): 78 for a number it does not
 * take. */
int mac_sys_b_kevent(rl_ctx *c, uint32_t nr, const uint64_t a[8], uint64_t r[2]);

/** @brief Guest descriptor fd is being closed: its knotes in every kqueue go (EV_VANISHED ones report it), and a
 * kqueue it was the last descriptor of is closed, waking its waiters with EBADF. 0, or EPERM for a kqueue guarded
 * against close. */
int mac_kevent_close(uint64_t fd);
bool mac_kevent_is_guarded(const mac_fd *f);

/** @brief Whether guest descriptor f is a kqueue. */
bool mac_kevent_is_kq(const mac_fd *f);

/** @brief Signal sig was posted to the process (ignored or not), for EVFILT_SIGNAL; safe from any thread, takes no
 * lock. */
void mac_kevent_signal(int sig);

/** @brief A message was queued on some port, for EVFILT_MACHPORT; takes no lock. */
void mac_kevent_port(void);

/** @brief Something a kevent wait checks may have changed (the interval timer expired); takes no lock. */
void mac_kevent_kick(void);

/** @brief Whether a signal the process takes is pending, so a wait that signals end returns EINTR (signal.c). */
bool mac_signal_ready(void);

/** @brief Darwin errno of a host errno. */
int mac_errno(int host);

/** @brief Reads a NUL-terminated guest string of at most n-1 bytes into buf; false when unreadable. */
bool mac_get_str(char *buf, uint64_t at, size_t n);

/** @brief Reserves size bytes (page rounded) of fresh anonymous memory with prot (VM bits) at a free place; 0 when out of room. */
uint64_t mac_alloc(uint64_t size, uint32_t prot);

/** @brief The core's protection for Darwin VM protection bits. */
uint32_t mac_vm_perm(uint32_t prot);

/**
 * @brief A BSD system call: number nr, arguments a. On success returns 0 and the results in r[0] and r[1]; on failure
 * returns the Darwin errno. RL_PENDING through *pend when the process exits.
 */
int mac_bsd(rl_ctx *c, uint8_t *mem, uint32_t nr, const uint64_t a[8], uint64_t r[2], int *pend);

/** @brief A Mach trap: number nr (positive), arguments a; the kern_return_t or the trap's own result. */
uint64_t mac_mach(rl_ctx *c, uint8_t *mem, uint32_t nr, const uint64_t a[8]);

/** @brief Logs a system call or trap under RELIFT_TRACE_OS (svc.c). */
void mac_log_call(const char *kind, const char *name, int64_t nr, const uint64_t a[8]);

/** @brief proc_info (BSD 336): dyld's image list (call 0xf) and PROC_PIDT_SHORTBSDINFO (call 2); others ENOSYS, named. */
int mac_proc_info(const uint64_t a[8], uint64_t r[2]);

/** @brief The image-list address dyld registered with proc_info call 0xf, or 0. */
uint64_t mac_dyld_images(void);

/** @brief The pbsi_flags this process reports: LP64, EXEC, IMPORTANCE_DONOR, CONTROLT with a controlling terminal,
 * TRACED under a debugger (runtime/tools/macos/pidinfo.c). */
uint32_t mac_shortbsdinfo_flags(void);

/** @brief csrctl (BSD 483): CSR_SYSCALL_CHECK answers EPERM, System Integrity Protection on, as on the Mac. */
int mac_csrctl(const uint64_t a[8]);

/** @brief sigreturn's infostyle forms that only set or clear the thread's SA_ONSTACK flag (xnu unix_signal.c): longjmp
 * uses them to restore it after leaving a signal handler. */
#define MAC_UC_SET_ALT_STACK 0x40000000u
#define MAC_UC_RESET_ALT_STACK 0x80000000u

int mac_sigreturn(rl_ctx *c, const uint64_t a[8], int *pend);
int mac_signal_call(rl_ctx *c, uint32_t nr, const uint64_t a[8], uint64_t r[2]);
int mac_signal_check(rl_ctx *c, uint64_t resume);
void mac_signal_install(void);
void mac_signal_reset(void);
void mac_signal_restore_mask(uint32_t mask);
int mac_timer_call(rl_ctx *c, bool set, const uint64_t a[8]);
void mac_timer_reset(rl_ctx *c);
uint32_t mac_timer_take(void);
void mac_timer_wait(void);
/** @brief Waits up to ns (UINT64_MAX: no limit) for the interval timer to expire or a signal to be posted since the
 * count of posts was seen (mac_timer_kicks), and counts a post, waking such waiters (sigtimer.c). */
uint32_t mac_timer_kicks(void);
void mac_timer_nap(uint64_t ns, uint32_t seen);
void mac_timer_kick(void);
/** @brief Sleeps until mach_absolute_time reaches abs (0: no deadline) unless a signal the thread takes is posted
 * first: 0 when the time came, KERN_ABORTED (14) when a signal ended the sleep (signal.c). */
int32_t mac_signal_sleep_until(uint64_t abs);
bool mac_signal_span(uint64_t at, uint64_t size, unsigned perm);
bool mac_sigframe_register(const rl_ctx *c, uint64_t uc, uint64_t token);
void mac_sigframe_clear(void);
void mac_set_alt_stack(bool on);

/** @brief Whether the calling thread is flagged as on its alternate signal stack (sigreturn's forms). */
bool mac_on_alt_stack(void);

/** @brief crossarch_trap (BSD 38): ENOTSUP, a process that is not translated. */
int mac_crossarch_trap(void);

/** @brief The link info map_with_linking_np passes (struct mwl_info_hdr, version 7), parsed; it points into the
 * caller's copy. */
typedef struct mac_link {
    uint16_t page_size;
    uint16_t format;
    uint64_t slide;
    uint64_t image;
    const uint8_t *binds;
    uint32_t bind_count;
    const uint8_t *chains;
    uint32_t chains_size;
} mac_link;

/** @brief Parses size bytes of link info; 0, or EINVAL as xnu answers a header it does not take. */
int mac_link_parse(const uint8_t *info, uint64_t size, mac_link *l);

/** @brief Applies the chained fixups of every chain page in [lo, hi) to guest memory; 0, or EINVAL for a chain that
 * leaves its page or names a bind it does not have. */
int mac_link_apply(const mac_link *l, uint64_t lo, uint64_t hi);

struct mh_file;
/** @brief The status of the file open at guest descriptor fd, as fstat answers it (the program file and the shared
 * cache as the guest sees them): 0 or the Darwin errno. */
int mac_fstat_of(uint64_t fd, struct mh_file *out);
/** @brief The status of the guest path at path_at relative to guest directory descriptor dirfd (-2 the working
 * directory), as stat or lstat (nofollow) answer it: 0 or the Darwin errno. */
int mac_stat_of(int64_t dirfd, uint64_t path_at, bool nofollow, struct mh_file *out);
/** @brief The struct statfs (64-bit inodes, 2168 bytes) of the volume holding guest path path, or the file open at
 * guest descriptor fd when path is NULL, into out (fs.c): 0 or the Darwin errno. */
int mac_statfs64_of(const char *path, uint64_t fd, uint8_t out[2168]);
/** @brief The struct statfs records of every volume the guest can see, at most max into out (fs.c); how many there
 * are, or minus the Darwin errno. */
int64_t mac_statfs64_all(uint8_t *out, uint64_t max);
/** @brief getfsstat64 (BSD 347): the volumes the guest can see (fs.c), in the Mac's struct statfs; with no buffer, how
 * many. */
int mac_getfsstat(uint64_t buf, uint64_t size, uint64_t r[2]);

/** @brief getattrlist (BSD 220) for the common and volume attributes dyld and libxpc ask for (fs.c); others EINVAL,
 * named. */
int mac_getattrlist(const uint64_t a[8], uint64_t r[2]);

/** @brief fgetattrlist (BSD 228): getattrlist for the object open at a descriptor (fs.c). */
int mac_fgetattrlist(const uint64_t a[8], uint64_t r[2]);

/** @brief fstatfs64 (BSD 346): the struct statfs of the volume holding the descriptor's file (fs.c). */
int mac_fstatfs(uint64_t fd, uint64_t buf);

/** @brief getdirentries64 (BSD 344) in the Mac's record layout (fs.c). */
int mac_getdirentries64(uint64_t fd, uint64_t buf, uint64_t size, uint64_t basep, uint64_t r[2]);

/** @brief getattrlistbulk (BSD 461) for the attributes /bin/ls asks (fs.c); others ENOSYS, named. */
int mac_getattrlistbulk(const uint64_t a[8], uint64_t r[2]);

/** @brief The name of the one POSIX shared memory object the layer serves: the Mac's feature flags, read-only, from
 * the copy the import stored (rl_macos_program.feature_flags_path). */
#define MAC_FEATURE_FLAGS_SHM "com.apple.featureflags.shm"

/** @brief shm_open (BSD 266) of name with flags oflag: MAC_FEATURE_FLAGS_SHM read-only as a descriptor of its bytes;
 * any other name, or a write or create, is not answered (ENOSYS) and named. */
int mac_shm_open(const char *name, uint64_t oflag, uint64_t r[2]);

/** @brief Whether a fixed mapping of size bytes at at reaches above the guest window (2^MAC_RESERVE_BITS); names it
 * when it does. The caller refuses it, as GAPS.md says, and never maps it elsewhere. */
bool mac_beyond_window(uint64_t at, uint64_t size);

/** @brief A Mach trap the layer answers: the xnu name of the trap and its handler. */
typedef struct mac_trap {
    const char *name;
    uint64_t (*fn)(rl_ctx *c, const uint64_t a[8]);
} mac_trap;

/** @brief The handler of Mach trap nr, or NULL when the layer does not answer it. */
const mac_trap *mac_mach_trap(uint32_t nr);


/** @brief A new semaphore with value (sem.c): its fresh port name, or 0 (table full or value negative). */
uint32_t mac_sem_create(int32_t value);

/** @brief Destroys the semaphore of port, waking its waiters with KERN_INVALID_NAME; the kern_return_t. */
uint32_t mac_sem_destroy(uint32_t port);

/** @brief semaphore_signal (all: semaphore_signal_all): the kern_return_t. */
uint32_t mac_sem_signal(uint32_t port, bool all);

/** @brief semaphore_wait, blocking the calling thread at most timeout_ns (negative: for ever): the kern_return_t. */
uint32_t mac_sem_wait(uint32_t port, int64_t timeout_ns);

/** @brief The count of the semaphore of port, -1 when there is none (for tests). */
int32_t mac_sem_count(uint32_t port);

/** @brief The threads blocked on the semaphore of port, -1 when there is none (for tests). */
int32_t mac_sem_waiters(uint32_t port);

/** @brief mach_msg2_trap with the arguments a (mig.c): the mach_msg_return_t. */
uint64_t mac_mach_msg2(rl_ctx *c, const uint64_t a[8]);

/** @brief The name of BSD system call nr, or NULL. */
const char *mac_bsd_name(uint32_t nr);

/** @brief The name of Mach trap nr (positive), or NULL. */
const char *mac_mach_name(uint32_t nr);

/** @brief One sysctl value read on a real Mac (sysctl_table.c). */
typedef struct mac_sysctl {
    const char *name;
    int32_t mib[8];
    uint32_t mib_len;
    uint32_t kind;
    const uint8_t *value;
    uint32_t size;
} mac_sysctl;

extern const mac_sysctl mac_sysctls[];
extern const uint32_t mac_sysctl_count;

/** @brief A hw.optional sysctl of the CPU profile and its value (cpu_profile.c). */
typedef struct mac_cpu_flag {
    const char *name;
    uint32_t value;
} mac_cpu_flag;

extern const mac_cpu_flag mac_cpu_flags[];
extern const uint32_t mac_cpu_flag_count;
/** @brief hw.optional.arm.caps of the CPU profile. */
extern const uint8_t mac_cpu_caps[12];
/** @brief The commpage feature bits of the CPU profile. */
extern const uint64_t mac_cpu_commpage_features;

/**
 * @brief The value relift answers for the sysctl name when it describes the CPU (every hw.optional row), from the
 * profile and never from the captured table: its bytes and size in *v and *size; false for any other name.
 */
bool mac_cpu_sysctl(const char *name, const void **v, uint32_t *size);

/** @brief The signal numbers the layer ends a process with (the same on macOS, Linux and BSD hosts). */
#define MAC_SIGKILL 9
/** @brief abort_with_payload ends the process with SIGABRT (xnu's exit_with_reason). */
#define MAC_SIGABRT 6

/** @brief Ends the process by signal sig, as the kernel ends it on the Mac (die.c); returns only if it cannot. */
void mac_die_by_signal(int sig);

/** @brief The BRK hook (die.c): kills the process for xnu's fatal BRK range, -1 for any other immediate. */
int mac_brk(rl_ctx *c, uint8_t *mem, uint32_t imm);

/**
 * @brief Anonymous memory as mach_vm_map with no memory object maps it: at at when anywhere is 0, else at the next
 * free address aligned to mask + 1 (and to a page); zero-filled, with protection prot. Returns the address, 0 when it
 * cannot.
 */
uint64_t mac_map_anon(uint64_t at, uint64_t size, uint64_t mask, int anywhere, uint32_t prot);

/**
 * @brief A sysctl that is live state, computed now in the Mac's layout (kern.boottime, kern.usrstack64): its bytes in
 * out and its size; false for any other name (bsd.c).
 */
bool mac_live_sysctl(const char *name, uint8_t out[16], uint32_t *size);

/**
 * @brief The restartable ranges the task registered (mig.c), sorted by location: up to max of them into the arrays;
 * returns how many are registered. They are kept, not yet honored (GAPS.md, macOS guest).
 */
uint32_t mac_rr_get(uint64_t *location, uint16_t *length, uint16_t *recovery, uint32_t max);

/** @brief task_restartable_ranges_register's request in guest memory at buf (count at 32, ranges from 36): the
 * kern_return_t (mig.c). */
int32_t mac_rr_register_at(uint64_t buf);

/** @brief AddPAC of the macOS layout with key (0 IA, 1 IB, 2 DA, 3 DB) and the process's keys (start.c). */
uint64_t mac_pac_sign(uint64_t ptr, uint64_t modifier, unsigned key);

/** @brief Fills the commpage. */
void mac_commpage(void);

/** @brief mach_absolute_time now, in the process's ticks (24 MHz on arm64, nanoseconds for x86_64), and their rate. */
#if defined(RL_MAC_X64)
static inline uint64_t mac_ticks(rl_ctx *c) { (void)c; return rl_x86_rdtsc(); }
static inline uint64_t mac_tick_hz(void) { return 1000000000u; }
#else
static inline uint64_t mac_ticks(rl_ctx *c) { return rl_mrs_cntpct(c); }
static inline uint64_t mac_tick_hz(void) { return rl_mrs_cntfrq(); }
#endif

/** @brief The host address of guest address a (inside the space): the address table's under the x86_64 layout. */
static inline uint8_t *mac_host(uint64_t a) { return rl_vm_host(&mac.vm, a); }

bool mac_user_span(uint64_t at, uint64_t n, uint32_t need);
bool mac_copyin(void *dst, uint64_t at, uint64_t n);
bool mac_copyout(uint64_t at, const void *src, uint64_t n);

#if defined(RL_MAC_X64)
/** @brief Installs the x86_64 layer's trap hook: `syscall` and the faults of lifted code (x64.c). */
void mac_x64_install(void);
/** @brief The x86_64 commpage capability bits (x64.c). */
uint64_t mac_x86_caps(void);
/** @brief The value of an x86 feature's hw.optional sysctl from relift's CPU (x64.c); false for another name. */
bool mac_x86_feature_sysctl(const char *name, uint32_t *value);
#endif

#endif