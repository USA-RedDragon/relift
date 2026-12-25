/**
 * @file sys_proc.h
 * @brief The process, signal and key system calls of sys_*.c: their ids,
 * the x86-64 and i386 numbers that map to them, and the per-thread state
 * they keep (credentials, nice value, robust list).
 */
#ifndef RL_LINUX_SYS_PROC_H
#define RL_LINUX_SYS_PROC_H

#include <stdbool.h>
#include <stdint.h>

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
    bool keep_caps;
    /** @brief The supplementary groups, sorted. */
    lx_groups *groups;
} lx_cred;

/** @brief Per-thread state of the process calls, kept in lx_thread (zero for a thread that takes the process's start values). */
typedef struct lx_px {
    bool ready;
    lx_cred cred;
    int nice;
    uint64_t robust_head;
    uint64_t robust_len;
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
/** @brief The calling thread's credentials. */
lx_cred *lx_cred_cur(void);
/** @brief Whether the calling thread has capability cap in its effective set. */
bool lx_cred_capable(int cap);
/**
 * @brief Seeds the start credentials (the host's unless set here) for the
 * tests: ids, groups and whether capabilities follow euid 0.
 */
void lx_cred_seed(const uint32_t uid[3], const uint32_t gid[3], const uint32_t *groups, uint32_t ngroups, bool privileged);

/** @brief The handlers of sys_*.c by id, or NULL. */
struct rl_ctx;
typedef int64_t lx_px_fn(struct rl_ctx *c, uint8_t *mem, const uint64_t a[6]);
lx_px_fn *lx_px_call(uint32_t nr);

/** @brief The i386 16-bit uid calls (setuid, setreuid, getresuid, getgroups...): the call by i386 number, its arguments widened (-1 for 0xffff) and its results narrowed (65534 for an id above 65535). */
int64_t lx_i386_id16(struct rl_ctx *c, uint8_t *mem, uint32_t nr, const uint64_t a[6]);

#endif
