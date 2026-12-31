/**
 * @file lxmisc.h
 * @brief The memory, time, IPC and socket batch calls of sys_mem.c and the
 * files after it: their numbers in each ABI (those abi.h, abi_x64.h and
 * abi_i386.h do not name), the dispatch tables lx_dispatch reaches them
 * through, and the address map hooks mem.c and the fork path call.
 */
#ifndef RL_LINUX_LXMISC_H
#define RL_LINUX_LXMISC_H

#include "linux_priv.h"

enum {
    NR_timer_create = 107,
    NR_timer_gettime = 108,
    NR_timer_getoverrun = 109,
    NR_timer_settime = 110,
    NR_timer_delete = 111,
    NR_clock_settime = 112,
    NR_settimeofday = 170,
    NR_adjtimex = 171,
    NR_mq_open = 180,
    NR_mq_unlink = 181,
    NR_mq_timedsend = 182,
    NR_mq_timedreceive = 183,
    NR_mq_notify = 184,
    NR_mq_getsetattr = 185,
    NR_msgget = 186,
    NR_msgctl = 187,
    NR_msgrcv = 188,
    NR_msgsnd = 189,
    NR_semget = 190,
    NR_semctl = 191,
    NR_semtimedop = 192,
    NR_semop = 193,
    NR_shmget = 194,
    NR_shmctl = 195,
    NR_shmat = 196,
    NR_shmdt = 197,
    NR_readahead = 213,
    NR_fadvise64 = 223,
    NR_msync = 227,
    NR_mlock = 228,
    NR_munlock = 229,
    NR_mlockall = 230,
    NR_munlockall = 231,
    NR_mincore = 232,
    NR_remap_file_pages = 234,
    NR_mbind = 235,
    NR_get_mempolicy = 236,
    NR_set_mempolicy = 237,
    NR_migrate_pages = 238,
    NR_move_pages = 239,
    NR_recvmmsg = 243,
    NR_clock_adjtime = 266,
    NR_sendmmsg = 269,
    NR_membarrier = 283,
    NR_mlock2 = 284,
    NR_pkey_mprotect = 288,
    NR_pkey_alloc = 289,
    NR_pkey_free = 290,
    NR_process_madvise = 440,
    NR_process_mrelease = 448,
    NR_set_mempolicy_home_node = 450,
    NR_cachestat = 451,
    NR_map_shadow_stack = 453,
    NR_mseal = 462,
};

enum {
    X64_msync = 26,
    X64_mincore = 27,
    X64_shmget = 29,
    X64_shmat = 30,
    X64_shmctl = 31,
    X64_alarm = 37,
    X64_semget = 64,
    X64_semop = 65,
    X64_semctl = 66,
    X64_shmdt = 67,
    X64_msgget = 68,
    X64_msgsnd = 69,
    X64_msgrcv = 70,
    X64_msgctl = 71,
    X64_utime = 132,
    X64_mlock = 149,
    X64_munlock = 150,
    X64_mlockall = 151,
    X64_munlockall = 152,
    X64_adjtimex = 159,
    X64_settimeofday = 164,
    X64_readahead = 187,
    X64_remap_file_pages = 216,
    X64_semtimedop = 220,
    X64_fadvise64 = 221,
    X64_timer_create = 222,
    X64_timer_settime = 223,
    X64_timer_gettime = 224,
    X64_timer_getoverrun = 225,
    X64_timer_delete = 226,
    X64_clock_settime = 227,
    X64_utimes = 235,
    X64_mbind = 237,
    X64_set_mempolicy = 238,
    X64_get_mempolicy = 239,
    X64_mq_open = 240,
    X64_mq_unlink = 241,
    X64_mq_timedsend = 242,
    X64_mq_timedreceive = 243,
    X64_mq_notify = 244,
    X64_mq_getsetattr = 245,
    X64_migrate_pages = 256,
    X64_move_pages = 279,
    X64_recvmmsg = 299,
    X64_clock_adjtime = 305,
    X64_sendmmsg = 307,
    X64_membarrier = 324,
    X64_mlock2 = 325,
    X64_pkey_mprotect = 329,
    X64_pkey_alloc = 330,
    X64_pkey_free = 331,
    X64_process_madvise = 440,
    X64_process_mrelease = 448,
    X64_set_mempolicy_home_node = 450,
    X64_cachestat = 451,
    X64_map_shadow_stack = 453,
    X64_mseal = 462,
};

enum {
    I386_time = 13,
    I386_stime = 25,
    I386_alarm = 27,
    I386_utime = 30,
    I386_settimeofday = 79,
    I386_ipc = 117,
    I386_adjtimex = 124,
    I386_msync = 144,
    I386_mlock = 150,
    I386_munlock = 151,
    I386_mlockall = 152,
    I386_munlockall = 153,
    I386_mincore = 218,
    I386_readahead = 225,
    I386_fadvise64 = 250,
    I386_remap_file_pages = 257,
    I386_timer_create = 259,
    I386_timer_settime = 260,
    I386_timer_gettime = 261,
    I386_timer_getoverrun = 262,
    I386_timer_delete = 263,
    I386_clock_settime = 264,
    I386_utimes = 271,
    I386_fadvise64_64 = 272,
    I386_mbind = 274,
    I386_get_mempolicy = 275,
    I386_set_mempolicy = 276,
    I386_mq_open = 277,
    I386_mq_unlink = 278,
    I386_mq_timedsend = 279,
    I386_mq_timedreceive = 280,
    I386_mq_notify = 281,
    I386_mq_getsetattr = 282,
    I386_migrate_pages = 294,
    I386_move_pages = 317,
    I386_recvmmsg = 337,
    I386_clock_adjtime = 343,
    I386_sendmmsg = 345,
    I386_membarrier = 375,
    I386_mlock2 = 376,
    I386_pkey_mprotect = 380,
    I386_pkey_alloc = 381,
    I386_pkey_free = 382,
    I386_semget = 393,
    I386_semctl = 394,
    I386_shmget = 395,
    I386_shmctl = 396,
    I386_shmat = 397,
    I386_shmdt = 398,
    I386_msgget = 399,
    I386_msgsnd = 400,
    I386_msgrcv = 401,
    I386_msgctl = 402,
    I386_clock_settime64 = 404,
    I386_clock_adjtime64 = 405,
    I386_timer_gettime64 = 408,
    I386_timer_settime64 = 409,
    I386_recvmmsg_time64 = 417,
    I386_mq_timedsend_time64 = 418,
    I386_mq_timedreceive_time64 = 419,
    I386_semtimedop_time64 = 420,
    I386_process_madvise = 440,
    I386_process_mrelease = 448,
    I386_set_mempolicy_home_node = 450,
    I386_cachestat = 451,
    I386_map_shadow_stack = 453,
};

/** @brief socketcall(2)'s numbers for recvmmsg and sendmmsg. */
enum { I386_SYS_RECVMMSG = 19, I386_SYS_SENDMMSG = 20 };

/** @brief relift's own numbers for calls the arm64 table lacks (i386 time and stime, alarm, utime, utimes): the x86 maps send them here. */
enum { NR_lx_time = 1500, NR_lx_stime = 1501, NR_lx_alarm = 1502, NR_lx_utime = 1503, NR_lx_utimes = 1504, NR_lx_futimesat = 1505 };

/** @brief Called on the host thread the guest's main thread runs on: records it, for the per-thread processor clocks other threads read. */
void lx_time_main_here(void);

/** @brief Reads clock id (a static clock or a process or thread processor clock): 0 and *ns, or -EINVAL. */
int64_t lx_time_clock_read(int32_t id, int64_t *ns);
/** @brief Whether timer_create takes clock id: 0, -EINVAL (no such clock), -ENOTSUP (no timers on it) or -EPERM (an alarm clock without CAP_WAKE_ALARM). */
int64_t lx_time_timer_clock(int32_t id);
/** @brief The POSIX timers of sys_ptimer.c (timer_create to timer_delete), or NULL. */
lx_sys_fn *lx_ptimer_call(uint32_t nr);
/** @brief The helper thread's POSIX timer work: fires the timers that are due and returns the nanoseconds until the next, -1 for none. */
int64_t lx_ptimer_run(void);
/** @brief In a forked child: no POSIX timers (they are not inherited). */
void lx_ptimer_fork_child(void);

/** @brief alarm(2): sets ITIMER_REAL to seconds with no interval (0 disarms) and returns the seconds the old one had left, rounded as the kernel rounds. */
uint32_t lx_itimer_alarm(uint32_t seconds);

/** @brief The calls of these files that take a descriptor, run under lx_io_call: NULL for a number they do not take. */
lx_sys_fn *lx_misc_io_call(uint32_t nr);
/** @brief The other calls of these files: NULL for a number they do not take. */
lx_sys_fn *lx_misc_call(uint32_t nr);

/** @brief The time calls of sys_time.c (POSIX timers, clock and time setting, alarm, utime, utimes). */
lx_sys_fn *lx_time_call(uint32_t nr);
/** @brief The System V IPC and POSIX message queue calls that take a descriptor (the mq_ calls of sys_mq.c). */
lx_sys_fn *lx_ipc_io_call(uint32_t nr);
/** @brief The other IPC calls (sys_ipc.c, and mq_open and mq_unlink of sys_mq.c). */
lx_sys_fn *lx_ipc_call(uint32_t nr);
/** @brief The System V calls of sys_ipc.c. */
lx_sys_fn *lx_sysv_call(uint32_t nr);
/** @brief The POSIX message queue calls of sys_mq.c that take a descriptor. */
lx_sys_fn *lx_mq_io_call(uint32_t nr);
/** @brief Exchange queue attributes using the guest ABI's nonblocking bit. */
int64_t lx_mq_getsetattr(const uint64_t a[6], uint32_t nonblock);
/** @brief mq_open and mq_unlink. */
lx_sys_fn *lx_mq_call(uint32_t nr);
/** @brief The process ends: its SEM_UNDO adjustments are applied and its shared memory attaches dropped, as exit_sem and exit_shm do. */
void lx_ipc_exit(void);
/** @brief Before an execve: the process's shared memory attaches end with its address space (SEM_UNDO stays, as the kernel keeps it). */
void lx_ipc_exec(void);
/** @brief In a forked child: the inherited shared memory attaches count for it too; the IPC locks are made new. */
void lx_ipc_fork_child(void);
/** @brief Include an attach's intact host-page padding so discard unmaps the shared page instead of zeroing its bytes. */
uint64_t lx_ipc_unmap_size(uint64_t addr, uint64_t size);
/** @brief Under lx_big: pages of [addr, addr + size) were unmapped or replaced; a shared memory attach with no page left is detached. */
void lx_ipc_vma_unmapped(uint64_t addr, uint64_t size);
/** @brief Under lx_big: mremap moved [old, old + size) to at; shared memory attaches in it move too. */
void lx_ipc_vma_moved(uint64_t old, uint64_t at, uint64_t size);
/** @brief The socket batch calls of sys_net.c (sendmmsg, recvmmsg). */
lx_sys_fn *lx_netx_io_call(uint32_t nr);
/** @brief i386 ipc(2): the System V IPC multiplexer, a[0] the call and version, a[1] to a[5] its arguments. */
int64_t lx_i386_ipc(rl_ctx *c, uint8_t *mem, const uint64_t a[6]);

/** @brief The memory calls of sys_mem.c that take a descriptor. */
lx_sys_fn *lx_mem_io_call(uint32_t nr);
/** @brief The other memory calls of sys_mem.c. */
lx_sys_fn *lx_mem_call(uint32_t nr);

/** @brief mremap's MREMAP_DONTUNMAP. */
#define LX_MREMAP_DONTUNMAP 4u
/** @brief lx_vma_mapped's kind: the mapping is of a file. */
#define LX_MAP_FILE 1u
/** @brief lx_vma_mapped's kind: the mapping is shared. */
#define LX_MAP_SHARED 2u
#define LX_MAP_DONTFORK 4u
#define LX_MAP_AIO_RING 8u

/**
 * @brief Under lx_big, before mem.c changes [addr, addr + size) (an unmap, a
 * protection change, a remap or a fixed map over it): -EPERM when a page of it
 * is sealed (mseal), else 0.
 */
int64_t lx_vma_check_sealed(uint64_t addr, uint64_t size);
/** @brief Under lx_big, bytes before the first sealed page of the range. */
uint64_t lx_vma_unsealed_prefix(uint64_t addr, uint64_t size);
/** @brief Under lx_big, end of a single VMA for seal-sensitive advice. */
uint64_t lx_vma_advice_end(uint64_t addr, uint64_t end, int advice);
/** @brief Under lx_big, after mem.c unmapped [addr, addr + size): the range's locks, policies and flags end with it. */
void lx_vma_unmapped(uint64_t addr, uint64_t size);
/** @brief Under lx_big, after a new mapping of [addr, addr + size) of kind LX_MAP_*: mlockall(MCL_FUTURE) locks it. */
void lx_vma_mapped(uint64_t addr, uint64_t size, uint32_t kind);
bool lx_vma_aio_ring(uint64_t addr, uint64_t size);
/** @brief Under lx_big, after mremap moved [old, old + size) to at: its locks, policies and flags move with it. */
void lx_vma_moved(uint64_t old, uint64_t at, uint64_t size);
int64_t lx_vma_duplicate(uint64_t old, uint64_t at, uint64_t size, bool maymove);
/** @brief Under lx_big, pin the backing file, offset and mount of a new mapping. */
int64_t lx_vma_file(uint64_t addr, uint64_t size, int host, uint64_t off, uint64_t mount_id);
/** @brief Under lx_big, pin and replace a shared memory VMA in a single metadata update. */
int64_t lx_vma_shm(uint64_t addr, uint64_t size, int host);
/** @brief Under lx_big, after mremap grew a mapping by [addr, addr + size): the new pages take the state of the page at from (its locks only when keep_lock). */
void lx_vma_extend(uint64_t addr, uint64_t size, uint64_t from, bool keep_lock);
/** @brief Under lx_big, after pages of [addr, addr + size) became mapped: locks the host pages of its locked ranges. */
void lx_vma_locked_refresh(uint64_t addr, uint64_t size);
/** @brief Under lx_big: makes the mapped pages of [addr, addr + size) read as zero with guest permission perm. */
void lx_vma_zero(uint64_t addr, uint64_t size, uint32_t perm);
/** @brief Whether madvise advice is one the kernel knows. */
bool lx_madvise_valid(int advice);
/** @brief Under lx_big, madvise's per-range work over a mapped [addr, addr + size) of guest permission perm: 0 or -errno. */
int64_t lx_vma_advise(uint64_t addr, uint64_t size, int advice, uint32_t perm);
/** @brief Under lx_big, after mprotect gave [addr, addr + size) the guest permission perm: guard pages stay inaccessible. */
void lx_vma_protected(uint64_t addr, uint64_t size, uint32_t perm);
/** @brief In a forked child: drops MADV_DONTFORK ranges, zeroes MADV_WIPEONFORK ones, drops the locks and barrier registrations. */
void lx_mem_fork_child(void);
/** @brief A new thread child of parent: it takes parent's memory policy (set_mempolicy). */
void lx_mem_thread_clone(const lx_thread *parent, const lx_thread *child);
/** @brief Thread t ended: its memory policy goes. */
void lx_mem_thread_end(const lx_thread *t);

#endif
