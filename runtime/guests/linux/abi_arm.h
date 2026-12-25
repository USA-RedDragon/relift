/**
 * @file abi_arm.h
 * @brief Linux 32-bit Arm EABI kernel ABI values the architecture file uses:
 * the system call numbers (arch/arm/tools/syscall.tbl, abis common and eabi,
 * and the private calls of asm/unistd.h from 0x0f0000), the values where the
 * Arm uapi differs from the generic one, the kuser helper page
 * (Documentation/arch/arm/kernel_user_helpers.rst) and the offsets of the rt
 * signal frame (arch/arm/kernel/signal.c, asm/ucontext.h, asm/sigcontext.h,
 * asm/user.h). Guest memory is little-endian. It also declares what lifted
 * armel code calls in the Linux layer (arch_arm.c): the system call trap,
 * the thread pointer, the exclusive monitor, the coprocessor accesses a user
 * program may make and the preemption resume; the
 * register context is relift/arm32/abi.h's.
 */
#ifndef RL_LINUX_ABI_ARM_H
#define RL_LINUX_ABI_ARM_H

#include <relift/arm32/abi.h>

/** @brief EABI system call numbers. */
enum {
    ARM_exit = 1,
    ARM_fork = 2,
    ARM_read = 3,
    ARM_write = 4,
    ARM_open = 5,
    ARM_close = 6,
    ARM_link = 9,
    ARM_unlink = 10,
    ARM_execve = 11,
    ARM_chdir = 12,
    ARM_chmod = 15,
    ARM_lseek = 19,
    ARM_getpid = 20,
    ARM_getuid = 24,
    ARM_pause = 29,
    ARM_access = 33,
    ARM_sync = 36,
    ARM_kill = 37,
    ARM_rename = 38,
    ARM_mkdir = 39,
    ARM_rmdir = 40,
    ARM_dup = 41,
    ARM_pipe = 42,
    ARM_times = 43,
    ARM_brk = 45,
    ARM_getgid = 47,
    ARM_geteuid = 49,
    ARM_getegid = 50,
    ARM_ioctl = 54,
    ARM_fcntl = 55,
    ARM_setpgid = 57,
    ARM_umask = 60,
    ARM_chroot = 61,
    ARM_dup2 = 63,
    ARM_getppid = 64,
    ARM_setsid = 66,
    ARM_setrlimit = 75,
    ARM_getrusage = 77,
    ARM_gettimeofday = 78,
    ARM_symlink = 83,
    ARM_readlink = 85,
    ARM_munmap = 91,
    ARM_truncate = 92,
    ARM_ftruncate = 93,
    ARM_fchmod = 94,
    ARM_fchown = 95,
    ARM_getpriority = 96,
    ARM_setpriority = 97,
    ARM_setitimer = 104,
    ARM_getitimer = 105,
    ARM_wait4 = 114,
    ARM_sysinfo = 116,
    ARM_fsync = 118,
    ARM_sigreturn = 119,
    ARM_clone = 120,
    ARM_uname = 122,
    ARM_mprotect = 125,
    ARM_getpgid = 132,
    ARM_fchdir = 133,
    ARM_llseek = 140,
    ARM_newselect = 142,
    ARM_flock = 143,
    ARM_readv = 145,
    ARM_writev = 146,
    ARM_getsid = 147,
    ARM_fdatasync = 148,
    ARM_sched_getscheduler = 157,
    ARM_sched_yield = 158,
    ARM_nanosleep = 162,
    ARM_mremap = 163,
    ARM_getresuid = 165,
    ARM_poll = 168,
    ARM_getresgid = 171,
    ARM_prctl = 172,
    ARM_rt_sigreturn = 173,
    ARM_rt_sigaction = 174,
    ARM_rt_sigprocmask = 175,
    ARM_rt_sigpending = 176,
    ARM_rt_sigtimedwait = 177,
    ARM_rt_sigsuspend = 179,
    ARM_pread64 = 180,
    ARM_pwrite64 = 181,
    ARM_getcwd = 183,
    ARM_capget = 184,
    ARM_capset = 185,
    ARM_sigaltstack = 186,
    ARM_sendfile = 187,
    ARM_vfork = 190,
    ARM_ugetrlimit = 191,
    ARM_mmap2 = 192,
    ARM_truncate64 = 193,
    ARM_ftruncate64 = 194,
    ARM_stat64 = 195,
    ARM_lstat64 = 196,
    ARM_fstat64 = 197,
    ARM_lchown32 = 198,
    ARM_getuid32 = 199,
    ARM_getgid32 = 200,
    ARM_geteuid32 = 201,
    ARM_getegid32 = 202,
    ARM_setreuid32 = 203,
    ARM_setregid32 = 204,
    ARM_getgroups32 = 205,
    ARM_setgroups32 = 206,
    ARM_fchown32 = 207,
    ARM_setresuid32 = 208,
    ARM_getresuid32 = 209,
    ARM_setresgid32 = 210,
    ARM_getresgid32 = 211,
    ARM_chown32 = 212,
    ARM_setuid32 = 213,
    ARM_setgid32 = 214,
    ARM_setfsuid32 = 215,
    ARM_setfsgid32 = 216,
    ARM_getdents64 = 217,
    ARM_madvise = 220,
    ARM_fcntl64 = 221,
    ARM_gettid = 224,
    ARM_setxattr = 226,
    ARM_lsetxattr = 227,
    ARM_fsetxattr = 228,
    ARM_getxattr = 229,
    ARM_lgetxattr = 230,
    ARM_fgetxattr = 231,
    ARM_listxattr = 232,
    ARM_llistxattr = 233,
    ARM_flistxattr = 234,
    ARM_removexattr = 235,
    ARM_lremovexattr = 236,
    ARM_fremovexattr = 237,
    ARM_tkill = 238,
    ARM_futex = 240,
    ARM_sched_setaffinity = 241,
    ARM_sched_getaffinity = 242,
    ARM_exit_group = 248,
    ARM_epoll_create = 250,
    ARM_epoll_ctl = 251,
    ARM_epoll_wait = 252,
    ARM_set_tid_address = 256,
    ARM_clock_gettime = 263,
    ARM_clock_getres = 264,
    ARM_clock_nanosleep = 265,
    ARM_statfs64 = 266,
    ARM_fstatfs64 = 267,
    ARM_tgkill = 268,
    ARM_socket = 281,
    ARM_bind = 282,
    ARM_connect = 283,
    ARM_listen = 284,
    ARM_accept = 285,
    ARM_getsockname = 286,
    ARM_getpeername = 287,
    ARM_socketpair = 288,
    ARM_send = 289,
    ARM_sendto = 290,
    ARM_recv = 291,
    ARM_recvfrom = 292,
    ARM_shutdown = 293,
    ARM_setsockopt = 294,
    ARM_getsockopt = 295,
    ARM_sendmsg = 296,
    ARM_recvmsg = 297,
    ARM_inotify_add_watch = 317,
    ARM_inotify_rm_watch = 318,
    ARM_openat = 322,
    ARM_mkdirat = 323,
    ARM_mknodat = 324,
    ARM_fchownat = 325,
    ARM_fstatat64 = 327,
    ARM_unlinkat = 328,
    ARM_renameat = 329,
    ARM_linkat = 330,
    ARM_symlinkat = 331,
    ARM_readlinkat = 332,
    ARM_fchmodat = 333,
    ARM_faccessat = 334,
    ARM_pselect6 = 335,
    ARM_ppoll = 336,
    ARM_set_robust_list = 338,
    ARM_get_robust_list = 339,
    ARM_splice = 340,
    ARM_arm_sync_file_range = 341,
    ARM_tee = 342,
    ARM_vmsplice = 343,
    ARM_epoll_pwait = 346,
    ARM_utimensat = 348,
    ARM_timerfd_create = 350,
    ARM_fallocate = 352,
    ARM_timerfd_settime = 353,
    ARM_timerfd_gettime = 354,
    ARM_eventfd2 = 356,
    ARM_epoll_create1 = 357,
    ARM_dup3 = 358,
    ARM_pipe2 = 359,
    ARM_inotify_init1 = 360,
    ARM_preadv = 361,
    ARM_pwritev = 362,
    ARM_accept4 = 366,
    ARM_prlimit64 = 369,
    ARM_syncfs = 373,
    ARM_renameat2 = 382,
    ARM_getrandom = 384,
    ARM_memfd_create = 385,
    ARM_copy_file_range = 391,
    ARM_preadv2 = 392,
    ARM_pwritev2 = 393,
    ARM_statx = 397,
    ARM_rseq = 398,
    ARM_clock_gettime64 = 403,
    ARM_clock_getres_time64 = 406,
    ARM_clock_nanosleep_time64 = 407,
    ARM_timerfd_gettime64 = 410,
    ARM_timerfd_settime64 = 411,
    ARM_utimensat_time64 = 412,
    ARM_pselect6_time64 = 413,
    ARM_ppoll_time64 = 414,
    ARM_rt_sigtimedwait_time64 = 421,
    ARM_futex_time64 = 422,
    ARM_clone3 = 435,
    ARM_close_range = 436,
    ARM_openat2 = 437,
    ARM_faccessat2 = 439,
    ARM_fchmodat2 = 452,
    ARM_breakpoint = 0xf0001,
    ARM_cacheflush = 0xf0002,
    ARM_usr26 = 0xf0003,
    ARM_usr32 = 0xf0004,
    ARM_set_tls = 0xf0005,
    ARM_get_tls = 0xf0006,
};

/** @brief Open flags of the Arm uapi (asm/fcntl.h); they equal the layer's generic values. */
enum { ARM_O_DIRECTORY = 040000, ARM_O_NOFOLLOW = 0100000, ARM_O_DIRECT = 0200000, ARM_O_LARGEFILE = 0400000 };

/** @brief AT_HWCAP bits (asm/hwcap.h). */
enum {
    ARM_HWCAP_SWP = 1 << 0,
    ARM_HWCAP_HALF = 1 << 1,
    ARM_HWCAP_THUMB = 1 << 2,
    ARM_HWCAP_FAST_MULT = 1 << 4,
    ARM_HWCAP_VFP = 1 << 6,
    ARM_HWCAP_EDSP = 1 << 7,
    ARM_HWCAP_TLS = 1 << 15,
};

/**
 * @brief The kuser helper page: its base, the signal return a handler
 * without SA_RESTORER returns to (where the kernel kept sigreturn_codes in
 * the vector page), the helpers' addresses, and the version word (the
 * number of 32-byte helper slots).
 */
enum {
    ARM_KUSER_PAGE = 0xffff0000u,
    ARM_SIGRETURN_CODE = 0xffff0500u,
    ARM_KUSER_CMPXCHG64 = 0xffff0f60u,
    ARM_KUSER_MEMORY_BARRIER = 0xffff0fa0u,
    ARM_KUSER_CMPXCHG = 0xffff0fc0u,
    ARM_KUSER_GET_TLS = 0xffff0fe0u,
    ARM_KUSER_VERSION = 0xffff0ffcu,
    ARM_KUSER_HELPERS = 5,
};

/**
 * @brief The rt signal frame (struct rt_sigframe): siginfo, then the
 * ucontext (flags, link, stack_t, struct sigcontext, the 64-bit mask padded
 * to 128 bytes, then uc_regspace with the VFP block and an end marker), then
 * four retcode words.
 */
enum {
    ARM_FRAME_INFO = 0,
    ARM_FRAME_UC = 128,
    ARM_UC_FLAGS = 0,
    ARM_UC_LINK = 4,
    ARM_UC_STACK = 8,
    ARM_UC_MCONTEXT = 20,
    ARM_UC_SIGMASK = 104,
    ARM_UC_REGSPACE = 232,
    ARM_UC_BYTES = ARM_UC_REGSPACE + 512,
    ARM_FRAME_RETCODE = ARM_FRAME_UC + ARM_UC_BYTES,
    ARM_FRAME_BYTES = ARM_FRAME_RETCODE + 16,
    ARM_SC_TRAP_NO = 0,
    ARM_SC_ERROR_CODE = 4,
    ARM_SC_OLDMASK = 8,
    ARM_SC_R0 = 12,
    ARM_SC_PC = ARM_SC_R0 + 4 * 15,
    ARM_SC_CPSR = ARM_SC_PC + 4,
    ARM_SC_FAULT_ADDRESS = ARM_SC_CPSR + 4,
    ARM_VFP_MAGIC = 0x56465001,
    ARM_VFP_BYTES = 288,
    ARM_VFP_REGS = 8,
    ARM_VFP_FPSCR = ARM_VFP_REGS + 256,
    ARM_VFP_FPEXC = ARM_VFP_REGS + 264,
};

_Static_assert(ARM_FRAME_BYTES == 888, "struct rt_sigframe is 888 bytes");
_Static_assert(ARM_SC_FAULT_ADDRESS + 4 == ARM_UC_SIGMASK - ARM_UC_MCONTEXT, "struct sigcontext is 21 words");

/** @brief struct statfs64 of Arm (asm/statfs.h: packed, aligned 4), 84 bytes. */
#define ARM_STATFS64_BYTES 84

/** @brief `svc`: the system call in r7 with r0 to r6, the result in r0; next is the address after the instruction. Returns RL_OK to go on there, RL_PENDING to unwind. */
RL_RUNTIME_API int rl_lx_arm_svc(rl_ctx *c, uint8_t *mem, uint32_t next);
/** @brief MRC p15, 0, Rt, c13, c0, 3 (TPIDRURO): the thread pointer set_tls or CLONE_SETTLS set. */
RL_RUNTIME_API uint32_t rl_lx_arm_tls(rl_ctx *c);
/** @brief LDREX of n bytes (1, 2, 4 or 8) at a: the value, zero-extended, and the thread's reservation on it. */
RL_RUNTIME_API uint64_t rl_lx_arm_excl_load(rl_ctx *c, uint8_t *mem, uint32_t a, unsigned n);
/** @brief STREX of n bytes of v at a: 0 when it stored (the reservation held and the memory still holds the loaded value), 1 when not. */
RL_RUNTIME_API uint32_t rl_lx_arm_excl_store(rl_ctx *c, uint8_t *mem, uint32_t a, unsigned n, uint64_t v);
/** @brief CLREX, when g: drops the thread's reservation. */
RL_RUNTIME_API void rl_lx_arm_clrex(rl_ctx *c, unsigned g);
/** @brief YIELD, WFE and SEV, when g: hints; the thread goes on. */
RL_RUNTIME_API void rl_lx_arm_hint(rl_ctx *c, unsigned g);
/** @brief A CP15 barrier operation (MCR p15, 0, Rt, c7, c10, 4 or 5; c7, c5, 4), when g: a full fence. */
RL_RUNTIME_API void rl_lx_arm_fence(unsigned g);
/** @brief MRC from a coprocessor register a user program may not read (key as relift-cpu-arm32 forms it): a stop report. */
RL_RUNTIME_API uint32_t rl_lx_arm_cp_read(rl_ctx *c, uint32_t key);
/** @brief An instruction user mode may not run (a coprocessor write by key, WFI as 0, FPEXC as 8), when g: a stop report. */
RL_RUNTIME_API void rl_lx_arm_privileged(rl_ctx *c, uint32_t key, unsigned g);
/** @brief A VFP short-vector operation run with FPSCR.LEN or STRIDE set: a stop report. */
RL_RUNTIME_API int rl_lx_arm_vfp_vector(rl_ctx *c, uint8_t *mem, uint64_t pc, uint32_t insn);
/** @brief A preemption check with resume: the safe point, then on at c->pc. */
RL_RUNTIME_API uint64_t rl_lx_arm_preempt_resume(rl_ctx *c, uint8_t *mem);
/** @brief Sets whether the build was emitted in trampoline mode. */
RL_RUNTIME_API void rl_lx_arm_set_trampoline(int on);
/** @brief Nonzero when the build was emitted in trampoline mode: calls are jumps and open no host frame. */
RL_RUNTIME_API extern int rl_lx_arm_trampolined;

/** @brief A lifted call that returns to ret: opens a host frame (rl_arm32_call), except in trampoline mode, whose calls are jumps. */
static inline void rl_lx_arm_call(rl_ctx *c, uint32_t ret)
{
    if (!rl_lx_arm_trampolined)
        rl_arm32_call(c, ret);
}

/** @brief The single-precision square root of the bit pattern a, rounded to nearest even. */
static inline uint32_t rl_lx_arm_fsqrt32(uint32_t a)
{
    float f;
    memcpy(&f, &a, sizeof f);
    f = __builtin_sqrtf(f);
    memcpy(&a, &f, sizeof a);
    return a;
}

/** @brief The double-precision rl_lx_arm_fsqrt32. */
static inline uint64_t rl_lx_arm_fsqrt64(uint64_t a)
{
    double f;
    memcpy(&f, &a, sizeof f);
    f = __builtin_sqrt(f);
    memcpy(&a, &f, sizeof a);
    return a;
}

#endif
