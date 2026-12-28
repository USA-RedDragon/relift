/**
 * @file abi_ppc.h
 * @brief Linux 32-bit PowerPC kernel ABI values the architecture file uses:
 * the system call numbers (arch/powerpc/kernel/syscalls/syscall.tbl, the
 * 32-bit and common rows), the open flags, mmap flags and ioctl requests
 * that differ from the generic ones, and the offsets of the 32-bit signal
 * frame (arch/powerpc/kernel/signal_32.c, asm/ucontext.h, asm/sigcontext.h).
 * Everything in guest memory is big-endian.
 */
#ifndef RL_LINUX_ABI_PPC_H
#define RL_LINUX_ABI_PPC_H

/** @brief 32-bit PowerPC system call numbers. */
enum {
    PPC_exit = 1,
    PPC_fork = 2,
    PPC_read = 3,
    PPC_write = 4,
    PPC_open = 5,
    PPC_close = 6,
    PPC_waitpid = 7,
    PPC_unlink = 10,
    PPC_execve = 11,
    PPC_chdir = 12,
    PPC_time = 13,
    PPC_chmod = 15,
    PPC_lseek = 19,
    PPC_getpid = 20,
    PPC_getuid = 24,
    PPC_pause = 29,
    PPC_access = 33,
    PPC_kill = 37,
    PPC_rename = 38,
    PPC_mkdir = 39,
    PPC_rmdir = 40,
    PPC_dup = 41,
    PPC_pipe = 42,
    PPC_times = 43,
    PPC_brk = 45,
    PPC_getgid = 47,
    PPC_geteuid = 49,
    PPC_getegid = 50,
    PPC_ioctl = 54,
    PPC_fcntl = 55,
    PPC_setpgid = 57,
    PPC_umask = 60,
    PPC_dup2 = 63,
    PPC_getppid = 64,
    PPC_setsid = 66,
    PPC_setrlimit = 75,
    PPC_getrlimit = 76,
    PPC_getrusage = 77,
    PPC_gettimeofday = 78,
    PPC_readlink = 85,
    PPC_mmap = 90,
    PPC_munmap = 91,
    PPC_ftruncate = 93,
    PPC_fchmod = 94,
    PPC_fchown = 95,
    PPC_getpriority = 96,
    PPC_setpriority = 97,
    PPC_socketcall = 102,
    PPC_setitimer = 104,
    PPC_getitimer = 105,
    PPC_wait4 = 114,
    PPC_sysinfo = 116,
    PPC_fsync = 118,
    PPC_sigreturn = 119,
    PPC_clone = 120,
    PPC_uname = 122,
    PPC_mprotect = 125,
    PPC_getpgid = 132,
    PPC_fchdir = 133,
    PPC_llseek = 140,
    PPC_newselect = 142,
    PPC_flock = 143,
    PPC_readv = 145,
    PPC_writev = 146,
    PPC_getsid = 147,
    PPC_fdatasync = 148,
    PPC_sched_getscheduler = 157,
    PPC_sched_yield = 158,
    PPC_nanosleep = 162,
    PPC_mremap = 163,
    PPC_getresuid = 165,
    PPC_poll = 167,
    PPC_getresgid = 170,
    PPC_prctl = 171,
    PPC_rt_sigreturn = 172,
    PPC_rt_sigaction = 173,
    PPC_rt_sigprocmask = 174,
    PPC_rt_sigpending = 175,
    PPC_rt_sigtimedwait = 176,
    PPC_rt_sigsuspend = 178,
    PPC_pread64 = 179,
    PPC_pwrite64 = 180,
    PPC_getcwd = 182,
    PPC_sigaltstack = 185,
    PPC_sendfile = 186,
    PPC_vfork = 189,
    PPC_ugetrlimit = 190,
    PPC_mmap2 = 192,
    PPC_truncate64 = 193,
    PPC_ftruncate64 = 194,
    PPC_stat64 = 195,
    PPC_lstat64 = 196,
    PPC_fstat64 = 197,
    PPC_getdents64 = 202,
    PPC_fcntl64 = 204,
    PPC_madvise = 205,
    PPC_gettid = 207,
    PPC_tkill = 208,
    PPC_futex = 221,
    PPC_sched_setaffinity = 222,
    PPC_sched_getaffinity = 223,
    PPC_set_tid_address = 232,
    PPC_exit_group = 234,
    PPC_epoll_create = 236,
    PPC_epoll_ctl = 237,
    PPC_epoll_wait = 238,
    PPC_clock_gettime = 246,
    PPC_clock_getres = 247,
    PPC_clock_nanosleep = 248,
    PPC_tgkill = 250,
    PPC_pselect6 = 280,
    PPC_ppoll = 281,
    PPC_openat = 286,
    PPC_mkdirat = 287,
    PPC_fchownat = 289,
    PPC_fstatat64 = 291,
    PPC_unlinkat = 292,
    PPC_renameat = 293,
    PPC_readlinkat = 296,
    PPC_fchmodat = 297,
    PPC_faccessat = 298,
    PPC_get_robust_list = 299,
    PPC_set_robust_list = 300,
    PPC_epoll_pwait = 303,
    PPC_utimensat = 304,
    PPC_timerfd_create = 306,
    PPC_timerfd_settime = 311,
    PPC_timerfd_gettime = 312,
    PPC_eventfd2 = 314,
    PPC_epoll_create1 = 315,
    PPC_dup3 = 316,
    PPC_pipe2 = 317,
    PPC_inotify_init1 = 318,
    PPC_prlimit64 = 325,
    PPC_socket = 326,
    PPC_bind = 327,
    PPC_connect = 328,
    PPC_listen = 329,
    PPC_accept = 330,
    PPC_getsockname = 331,
    PPC_getpeername = 332,
    PPC_socketpair = 333,
    PPC_sendto = 335,
    PPC_recvfrom = 337,
    PPC_shutdown = 338,
    PPC_setsockopt = 339,
    PPC_getsockopt = 340,
    PPC_sendmsg = 341,
    PPC_recvmsg = 342,
    PPC_accept4 = 344,
    PPC_getrandom = 359,
    PPC_memfd_create = 360,
    PPC_statx = 383,
    PPC_rseq = 387,
    PPC_clock_gettime64 = 403,
    PPC_clock_getres_time64 = 406,
    PPC_clock_nanosleep_time64 = 407,
    PPC_timerfd_gettime64 = 410,
    PPC_timerfd_settime64 = 411,
    PPC_utimensat_time64 = 412,
    PPC_pselect6_time64 = 413,
    PPC_ppoll_time64 = 414,
    PPC_rt_sigtimedwait_time64 = 421,
    PPC_futex_time64 = 422,
    PPC_clone3 = 435,
    PPC_close_range = 436,
    PPC_faccessat2 = 439,
    PPC_fchmodat2 = 452,
};

/** @brief Open flags where PowerPC differs from the generic values (asm/fcntl.h). */
enum { PPC_O_DIRECTORY = 040000, PPC_O_NOFOLLOW = 0100000, PPC_O_LARGEFILE = 0200000, PPC_O_DIRECT = 0400000 };

/** @brief mmap flags where PowerPC differs (asm/mman.h). */
enum { PPC_MAP_NORESERVE = 0x40, PPC_MAP_LOCKED = 0x80, L_MAP_LOCKED_GENERIC = 0x2000 };

/** @brief ioctl requests where PowerPC differs (asm/ioctls.h): the _IOR and _IOW forms. */
enum { PPC_TIOCGWINSZ = 0x40087468u, PPC_FIONREAD = 0x4004667fu, PPC_FIONBIO = 0x8004667eu };

/** @brief Auxiliary vector tags of PowerPC: the cache block sizes. */
enum { PPC_AT_DCACHEBSIZE = 19, PPC_AT_ICACHEBSIZE = 20, PPC_AT_UCACHEBSIZE = 21 };

/** @brief AT_HWCAP of a 750: PPC_FEATURE_32, PPC_FEATURE_HAS_FPU and PPC_FEATURE_HAS_MMU. */
#define PPC_HWCAP_750 0x8C000000u

/**
 * @brief The 32-bit rt signal frame: siginfo, then the ucontext whose
 * uc_regs points at its own mcontext (48 general register words, 32
 * doubles and FPSCR, two pad words, the vector registers), then the
 * trampoline words. The handler's stack pointer is the frame less
 * __SIGNAL_FRAMESIZE, with the old stack pointer as its back chain.
 */
enum {
    PPC_SIGNAL_FRAMESIZE = 64,
    PPC_FRAME_INFO = 0,
    PPC_FRAME_UC = 128,
    PPC_UC_FLAGS = 0,
    PPC_UC_LINK = 4,
    PPC_UC_STACK = 8,
    PPC_UC_REGS = 48,
    PPC_UC_SIGMASK = 52,
    PPC_UC_MCONTEXT = 192,
    PPC_MC_GREGS = 0,
    PPC_MC_FREGS = 192,
    PPC_MC_VREGS = 464,
    PPC_MC_BYTES = 464 + 33 * 16 + 16,
    PPC_FRAME_TRAMP = PPC_FRAME_UC + PPC_UC_MCONTEXT + PPC_MC_BYTES,
    PPC_FRAME_BYTES = PPC_FRAME_TRAMP + 16,
};

/** @brief Word indexes of the general register area (asm/ptrace.h PT_*). */
enum { PPC_PT_NIP = 32, PPC_PT_MSR = 33, PPC_PT_ORIG_R3 = 34, PPC_PT_CTR = 35, PPC_PT_LNK = 36, PPC_PT_XER = 37, PPC_PT_CCR = 38, PPC_PT_TRAP = 40 };

#endif
