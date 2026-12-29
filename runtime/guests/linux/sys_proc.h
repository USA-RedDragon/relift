/**
 * @file sys_proc.h
 * @brief The process, signal and key system calls of sys_*.c: their ids,
 * the x86-64 and i386 numbers that map to them, and the per-thread state
 * they keep (credentials, nice value, robust list).
 */
#ifndef RL_LINUX_SYS_PROC_H
#define RL_LINUX_SYS_PROC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { LX_NS_MOUNT = 0x20000, LX_NS_UTS = 0x04000000 };
uint64_t lx_ns_current_id(uint32_t type);
uint64_t lx_uts_namespace_id(void);
void lx_uts_namespace_restore(uint64_t id);

/** @brief asm-generic/unistd.h numbers of the calls sys_*.c handle. */
enum rl_linux_nr_proc {
    NR_capget = 90,
    NR_capset = 91,
    NR_setregid = 143,
    NR_setgid = 144,
    NR_setreuid = 145,
    NR_setuid = 146,
    NR_setresuid = 147,
    NR_setresgid = 149,
    NR_getgroups = 158,
    NR_setgroups = 159,
    NR_rt_sigqueueinfo = 138,
    NR_rt_tgsigqueueinfo = 240,
    NR_pidfd_send_signal = 424,
    NR_personality = 92,
    NR_waitid = 95,
    NR_restart_syscall = 128,
    NR_sched_setparam = 118,
    NR_sched_setscheduler = 119,
    NR_sched_getparam = 121,
    NR_sched_get_priority_max = 125,
    NR_sched_get_priority_min = 126,
    NR_sched_rr_get_interval = 127,
    NR_getcpu = 168,
    NR_sched_setattr = 274,
    NR_sched_getattr = 275,
    /** @brief nice(2) of i386: no asm-generic number, relift's own id. */
    NR_nice = 1001,
    NR_iopl = 1002,
    NR_unshare = 97,
    NR_setns = 268,
    NR_kcmp = 272,
    NR_bpf = 280,
    NR_ioperm = 1003,
    NR_sethostname = 161,
    NR_setdomainname = 162,
    NR_vhangup = 58,
    NR_acct = 89,
    NR_reboot = 142,
    NR_syslog = 116,
    NR_init_module = 105,
    NR_finit_module = 273,
    NR_delete_module = 106,
    NR_kexec_load = 104,
};

/** @brief x86-64 numbers (syscall_64.tbl) of the calls sys_*.c handle. */
enum rl_x64_nr_proc {
    X64_setuid = 105,
    X64_setgid = 106,
    X64_setpgid = 109,
    X64_getpgrp = 111,
    X64_setsid = 112,
    X64_setreuid = 113,
    X64_setregid = 114,
    X64_getgroups = 115,
    X64_setgroups = 116,
    X64_setresuid = 117,
    X64_setresgid = 119,
    X64_getpgid = 121,
    X64_getsid = 124,
    X64_capget = 125,
    X64_capset = 126,
    X64_getpriority = 140,
    X64_setpriority = 141,
    X64_flock = 73,
    X64_unshare = 272,
    X64_setns = 308,
    X64_kcmp = 312,
    X64_bpf = 321,
    X64_sethostname = 170,
    X64_setdomainname = 171,
    X64_vhangup = 153,
    X64_acct = 163,
    X64_reboot = 169,
    X64_syslog = 103,
    X64_init_module = 175,
    X64_finit_module = 313,
    X64_delete_module = 176,
    X64_kexec_load = 246,
    X64_modify_ldt = 154,
    X64_uprobe = 336,
    X64_iopl = 172,
    X64_ioperm = 173,
    X64_rt_sigqueueinfo = 129,
    X64_rt_tgsigqueueinfo = 297,
    X64_pidfd_send_signal = 424,
    X64_personality = 135,
    X64_restart_syscall = 219,
    X64_waitid = 247,
    X64_sched_setparam = 142,
    X64_sched_getparam = 143,
    X64_sched_setscheduler = 144,
    X64_sched_get_priority_max = 146,
    X64_sched_get_priority_min = 147,
    X64_sched_rr_get_interval = 148,
    X64_sched_setaffinity = 203,
    X64_getcpu = 309,
    X64_sched_setattr = 314,
    X64_sched_getattr = 315,
};

/** @brief i386 numbers (syscall_32.tbl) of the calls sys_*.c handle. */
enum rl_i386_nr_proc {
    I386_setuid = 23,
    I386_setgid = 46,
    I386_setpgid = 57,
    I386_getpgrp = 65,
    I386_setsid = 66,
    I386_setreuid = 70,
    I386_setregid = 71,
    I386_getgroups = 80,
    I386_setgroups = 81,
    I386_getpriority = 96,
    I386_setpriority = 97,
    I386_getpgid = 132,
    I386_getsid = 147,
    I386_setresuid = 164,
    I386_getresuid = 165,
    I386_setresgid = 170,
    I386_getresgid = 171,
    I386_capget = 184,
    I386_capset = 185,
    I386_setreuid32 = 203,
    I386_setregid32 = 204,
    I386_getgroups32 = 205,
    I386_setgroups32 = 206,
    I386_setresuid32 = 208,
    I386_getresuid32 = 209,
    I386_setresgid32 = 210,
    I386_getresgid32 = 211,
    I386_setuid32 = 213,
    I386_setgid32 = 214,
    I386_flock = 143,
    I386_mseal = 462,
    I386_arch_prctl = 384,
    I386_unshare = 310,
    I386_setns = 346,
    I386_kcmp = 349,
    I386_bpf = 357,
    I386_sethostname = 74,
    I386_setdomainname = 121,
    I386_vhangup = 111,
    I386_acct = 51,
    I386_reboot = 88,
    I386_syslog = 103,
    I386_init_module = 128,
    I386_finit_module = 350,
    I386_delete_module = 129,
    I386_kexec_load = 283,
    I386_modify_ldt = 123,
    I386_iopl = 110,
    I386_ioperm = 101,
    I386_olduname = 109,
    I386_oldolduname = 59,
    I386_signal = 48,
    I386_sigaction = 67,
    I386_sgetmask = 68,
    I386_ssetmask = 69,
    I386_sigsuspend = 72,
    I386_sigpending = 73,
    I386_sigprocmask = 126,
    I386_rt_sigqueueinfo = 178,
    I386_rt_tgsigqueueinfo = 335,
    I386_pidfd_send_signal = 424,
    I386_restart_syscall = 0,
    I386_personality = 136,
    I386_waitid = 284,
    I386_nice = 34,
    I386_sched_setparam = 154,
    I386_sched_getparam = 155,
    I386_sched_setscheduler = 156,
    I386_sched_getscheduler = 157,
    I386_sched_get_priority_max = 159,
    I386_sched_get_priority_min = 160,
    I386_sched_rr_get_interval = 161,
    I386_sched_setaffinity = 241,
    I386_getcpu = 318,
    I386_sched_setattr = 351,
    I386_sched_getattr = 352,
    I386_sched_rr_get_interval_time64 = 423,
};

/** @brief The most supplementary groups a process may have (NGROUPS_MAX). */
#define LX_NGROUPS_MAX 65536

/** @brief A capability set, bit n for capability n. */
typedef uint64_t lx_capset;

/** @brief A supplementary group list, shared by every thread that has it. */
typedef struct lx_groups {
    int refs;
    uint32_t n;
    uint32_t g[];
} lx_groups;

/** @brief A thread's credentials, as struct cred keeps them. */
typedef struct lx_cred {
    uint32_t uid, euid, suid, fsuid;
    uint32_t gid, egid, sgid, fsgid;
    lx_capset inheritable, permitted, effective, bounding, ambient;
    /** @brief The securebits (SECBIT_*): KEEP_CAPS is bit 4. */
    uint32_t securebits;
    /** @brief The supplementary groups, sorted. */
    lx_groups *groups;
} lx_cred;

/** @brief Per-thread state of the process calls, kept in lx_thread (zero for a thread that takes the process's start values). */
typedef struct lx_px {
    bool ready;
    bool no_new_privs;
    int32_t thread_keyring, session_keyring;
    lx_cred cred;
    /** @brief The nice value, -20 to 19. */
    int nice;
    /** @brief SCHED_OTHER 0, FIFO 1, RR 2, BATCH 3, IDLE 5, DEADLINE 6 or EXT 7. */
    int policy;
    /** @brief The real-time priority, 1 to 99 for FIFO and RR, else 0. */
    int rt_prio;
    /** @brief SCHED_RESET_ON_FORK. */
    bool reset_on_fork;
    /** @brief SCHED_DEADLINE runtime, deadline and period in nanoseconds. */
    uint64_t dl[3];
    /** @brief The utilization clamps (sched_attr util_min and util_max). */
    uint32_t util[2];
    /** @brief The CPUs the thread may run on, bit n for CPU n. */
    uint64_t affinity[16];
    /** @brief The host thread the guest thread runs on (hsched_self), once host_known. */
    uint64_t host;
    bool host_known;
    uint64_t robust_head;
    uint64_t robust_len;
    /** @brief The thread's name (PR_SET_NAME), once comm_set; the program's file name until then. */
    char comm[16];
    bool comm_set;
    /** @brief PR_SET_PDEATHSIG. */
    int32_t pdeathsig;
    /** @brief Timer slack in nanoseconds (0: slack_default, 0 there: 50 us), and the default a 0 restores. */
    uint64_t slack, slack_default;
    /** @brief PR_MCE_KILL policy plus 1, 0 for the default. */
    uint8_t mce;
    /** @brief Speculation controls (PR_SPEC_*) for store bypass, indirect branch and L1D flush, 0 for the default. */
    uint8_t spec[3];
    /** @brief The core-scheduling cookie (PR_SCHED_CORE), 0 for none. */
    uint64_t core_cookie;
    uint8_t seccomp;
    struct lx_filter *filter;
    /** @brief x86 PR_SET_TSC: 0 or PR_TSC_ENABLE 1, or PR_TSC_SIGSEGV 2. */
    uint8_t tsc;
    /** @brief arm64 pointer authentication keys disabled by PR_PAC_SET_ENABLED_KEYS. */
    uint8_t pac_disabled;
    /** @brief arm64 PR_SET_TAGGED_ADDR_CTRL. */
    uint8_t tagged;
} lx_px;

struct lx_thread;
/** @brief Every capability up to CAP_LAST_CAP. */
lx_capset lx_cap_all(void);
/** @brief Thread t's process state, filled with the process's start values on first use. */
lx_px *lx_px_of(struct lx_thread *t);
/** @brief A new thread takes its parent's credentials and nice value (clone). */
void lx_px_clone(struct lx_thread *child, struct lx_thread *parent);
/** @brief Thread t ends: walks its robust list and lets go of its credentials. */
void lx_px_end(struct lx_thread *t);
/** @brief A new thread starts on its host thread: the host takes the scheduling state its parent gave it. */
void lx_px_start(struct lx_thread *t);
/** @brief A clone's copy of its parent's scheduling state: SCHED_RESET_ON_FORK applies, and the host thread is not known yet. */
void lx_sched_clone(lx_px *px);
/** @brief In a forked child: the calling thread's host thread changed, and SCHED_RESET_ON_FORK applies. */
void lx_px_fork_child(void);
/** @brief Reads the host's start values of the process calls' limits (RLIMIT_NICE, RLIMIT_RTPRIO). */
void lx_px_init(void);
/** @brief Fills the scheduling state of a thread's first use: the calling host thread's when t is the caller. */
void lx_sched_start(struct lx_thread *t, lx_px *px);
/** @brief The handlers of sys_sched.c by id, or NULL. */
struct rl_ctx;
void lx_filter_ref(lx_px *px);
void lx_filter_drop(lx_px *px);
size_t lx_filter_save(const lx_px *px, char *out);
bool lx_filter_restore(lx_px *px, const char *state);
int64_t lx_seccomp(uint32_t op, uint32_t flags, uint64_t arg);
/** @brief Negative permits dispatch; otherwise the guest return or signal is already set. */
int lx_seccomp_check(struct rl_ctx *c, uint8_t *mem, uint32_t nr, const uint64_t args[6]);
typedef int64_t lx_px_fn(struct rl_ctx *c, uint8_t *mem, const uint64_t a[6]);
lx_px_fn *lx_sched_call(uint32_t nr);
/** @brief The handlers of sys_prctl.c by id (prctl), or NULL. */
lx_px_fn *lx_prctl_call(uint32_t nr);
/** @brief The architecture's prctl options (TSC, pointer authentication, tagged addresses), with the arguments widened; -EINVAL for an option it does not have. */
int64_t lx_arch_prctl(uint32_t option, const uint64_t a[6]);
/** @brief A new thread's prctl state: its timer slack default is its parent's slack, and it has no parent-death signal. */
void lx_prctl_clone(lx_px *child);
/** @brief A new process's per-process prctl state (lx_start). */
void lx_prctl_start(void);
/** @brief In a forked child: PR_SET_MDWE without NO_INHERIT and the parent-death signal reset as the kernel resets them. */
void lx_prctl_fork_child(void);
/** @brief PR_SET_MDWE's bits: PR_MDWE_REFUSE_EXEC_GAIN 1, PR_MDWE_NO_INHERIT 2. mmap and mprotect refuse a mapping that becomes executable and writable, or newly executable, while bit 0 is set. */
uint32_t lx_mdwe(void);
/** @brief PR_TIMER_CREATE_RESTORE_IDS: timer_create takes the id the caller asks for. */
bool lx_timer_restore_ids(void);
/** @brief PR_SET_PTRACER: the pid that may trace this process, -1 for any, 0 for the default. */
int64_t lx_ptracer(void);
/** @brief The calling task's no_new_privs bit. */
bool lx_no_new_privs(void);
/** @brief Sets no_new_privs (PR_SET_NO_NEW_PRIVS, seccomp). */
void lx_set_no_new_privs(void);
/** @brief The program's aux vector as start built it: the number of (type, value) pairs, AT_NULL included, and the pairs. */
size_t lx_auxv(const uint64_t **pairs);
/** @brief The handlers of sys_ns.c by id (unshare, setns, kcmp, bpf), or NULL. */
lx_px_fn *lx_ns_call(uint32_t nr);
/** @brief The handlers of sys_clone.c by id (clone3), or NULL. */
lx_px_fn *lx_clone_px_call(uint32_t nr);
/** @brief clone(2): the thread or fork lx_sys_clone makes, and with CLONE_PIDFD the child's pidfd written where the parent's tid would go. */
int64_t lx_clone_call(struct rl_ctx *c, uint8_t *mem, const uint64_t a[6]);
/** @brief The handlers of sys_priv.c by id, or NULL. */
lx_px_fn *lx_priv_call(uint32_t nr);
int32_t lx_modify_ldt(uint32_t op, uint64_t addr, uint32_t count);
/** @brief The i386 olduname (65-byte fields) or oldolduname (9-byte fields): the first five uname fields into buf. */
int64_t lx_i386_olduname(uint64_t buf, bool oldold);
/** @brief The node and domain names uname reports: the guest's own once it set them, else the host's node name and "(none)". */
void lx_uts_names(char nodename[65], char domainname[65]);
/** @brief In a forked child: the names' lock is free. */
void lx_uts_fork_child(void);
/** @brief The handlers of sys_sig.c by id, or NULL. */
lx_px_fn *lx_sig_call(uint32_t nr);
/** @brief The i386 calls on the old 32-bit signal set (signal, sigaction, sgetmask, ssetmask, sigsuspend, sigpending, sigprocmask), by i386 number. */
int64_t lx_i386_sig(struct rl_ctx *c, uint8_t *mem, uint32_t nr, const uint64_t a[6]);
/** @brief A pidfd names a thread, not its process (PIDFD_THREAD). */
#define LX_PIDFD_THREAD 1u
/**
 * @brief The pid a guest pidfd descriptor names, set by the file system
 * calls that make pidfds: the pid and LX_PIDFD_THREAD in *flags for a
 * thread's pidfd, or -EBADF for a descriptor that is no pidfd. NULL while
 * no pidfd can exist, which pidfd_send_signal answers with EBADF.
 */
extern int32_t (*lx_pidfd_lookup)(int fd, uint32_t *flags);
/** @brief The handlers of sys_wait.c by id, or NULL. */
lx_px_fn *lx_wait_call(uint32_t nr);
/** @brief Wait with guest signal numbers and code before errno in siginfo. */
int64_t lx_wait_swapped(uint32_t nr, const uint64_t a[6], int (*translate)(int));
/** @brief The process's personality (PER_* and its flags): READ_IMPLIES_EXEC for a program that asks for an executable stack until personality(2) sets it. */
uint32_t lx_personality(void);
/** @brief Sets the personality without the checks of personality(2) (an execve passing it on). */
void lx_personality_restore(uint32_t v);
/** @brief Walks thread t's robust futex list as the kernel does when t ends, and forgets it. */
void lx_robust_exit(struct lx_thread *t);
/** @brief Walks every thread's robust list: the process ends or execs. */
void lx_robust_exit_all(void);
/** @brief The calling thread's credentials. */
lx_cred *lx_cred_cur(void);
/** @brief Whether the calling thread has capability cap in its effective set. */
bool lx_cred_capable(int cap);
uint32_t lx_cred_setfsid(bool group, uint32_t id);
/**
 * @brief Seeds the start credentials (the host's unless set here) for the
 * tests: ids, groups and whether capabilities follow euid 0.
 */
void lx_cred_seed(const uint32_t uid[3], const uint32_t gid[3], const uint32_t *groups, uint32_t ngroups, bool privileged);

/** @brief The handlers of sys_*.c by id, or NULL. */
lx_px_fn *lx_px_call(uint32_t nr);

/** @brief The i386 16-bit uid calls (setuid, setreuid, getresuid, getgroups...): the call by i386 number, its arguments widened (-1 for 0xffff) and its results narrowed (65534 for an id above 65535). */
int64_t lx_i386_id16(struct rl_ctx *c, uint8_t *mem, uint32_t nr, const uint64_t a[6]);

#endif
