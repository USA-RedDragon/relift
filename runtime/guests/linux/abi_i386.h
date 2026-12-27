/**
 * @file abi_i386.h
 * @brief Linux i386 kernel ABI values that differ from the generic ones in
 * abi.h: system call numbers (asm/unistd_32.h), the open flags x86 spells
 * differently, the segment selectors of the TLS descriptors, and the sizes
 * of the 32-bit signal frame (asm/sigcontext.h, asm/ucontext.h).
 */
#ifndef RL_LINUX_ABI_I386_H
#define RL_LINUX_ABI_I386_H

/** @brief i386 system call numbers. */
enum rl_i386_nr {
    I386_exit = 1,
    I386_fork = 2,
    I386_read = 3,
    I386_write = 4,
    I386_open = 5,
    I386_close = 6,
    I386_waitpid = 7,
    I386_unlink = 10,
    I386_execve = 11,
    I386_execveat = 358,
    I386_chdir = 12,
    I386_chmod = 15,
    I386_lseek = 19,
    I386_getpid = 20,
    I386_getuid = 24,
    I386_pause = 29,
    I386_access = 33,
    I386_kill = 37,
    I386_rename = 38,
    I386_mkdir = 39,
    I386_rmdir = 40,
    I386_dup = 41,
    I386_pipe = 42,
    I386_times = 43,
    I386_brk = 45,
    I386_getgid = 47,
    I386_geteuid = 49,
    I386_getegid = 50,
    I386_ioctl = 54,
    I386_fcntl = 55,
    I386_umask = 60,
    I386_dup2 = 63,
    I386_getppid = 64,
    I386_setrlimit = 75,
    I386_getrlimit = 76,
    I386_getrusage = 77,
    I386_gettimeofday = 78,
    I386_readlink = 85,
    I386_old_mmap = 90,
    I386_munmap = 91,
    I386_fchmod = 94,
    I386_socketcall = 102,
    I386_setitimer = 104,
    I386_getitimer = 105,
    I386_wait4 = 114,
    I386_sysinfo = 116,
    I386_fsync = 118,
    I386_sigreturn = 119,
    I386_clone = 120,
    I386_uname = 122,
    I386_mprotect = 125,
    I386_llseek = 140,
    I386_readv = 145,
    I386_writev = 146,
    I386_fdatasync = 148,
    I386_sched_yield = 158,
    I386_nanosleep = 162,
    I386_mremap = 163,
    I386_poll = 168,
    I386_prctl = 172,
    I386_seccomp = 354,
    I386_ptrace = 26,
    I386_rt_sigreturn = 173,
    I386_rt_sigaction = 174,
    I386_rt_sigprocmask = 175,
    I386_rt_sigpending = 176,
    I386_rt_sigtimedwait = 177,
    I386_rt_sigsuspend = 179,
    I386_pread64 = 180,
    I386_pwrite64 = 181,
    I386_getcwd = 183,
    I386_sigaltstack = 186,
    I386_vfork = 190,
    I386_ugetrlimit = 191,
    I386_mmap2 = 192,
    I386_ftruncate64 = 194,
    I386_stat64 = 195,
    I386_lstat64 = 196,
    I386_fstat64 = 197,
    I386_getuid32 = 199,
    I386_getgid32 = 200,
    I386_geteuid32 = 201,
    I386_getegid32 = 202,
    I386_madvise = 219,
    I386_getdents64 = 220,
    I386_fcntl64 = 221,
    I386_gettid = 224,
    I386_tkill = 238,
    I386_futex = 240,
    I386_futex_waitv = 449,
    I386_futex_wake = 454,
    I386_futex_wait = 455,
    I386_futex_requeue = 456,
    I386_sched_getaffinity = 242,
    I386_set_thread_area = 243,
    I386_get_thread_area = 244,
    I386_exit_group = 252,
    I386_epoll_ctl = 255,
    I386_epoll_wait = 256,
    I386_set_tid_address = 258,
    I386_clock_gettime = 265,
    I386_clock_getres = 266,
    I386_clock_nanosleep = 267,
    I386_tgkill = 270,
    I386_openat = 295,
    I386_mkdirat = 296,
    I386_unlinkat = 301,
    I386_renameat = 302,
    I386_readlinkat = 305,
    I386_fchmodat = 306,
    I386_faccessat = 307,
    I386_pselect6 = 308,
    I386_ppoll = 309,
    I386_set_robust_list = 311,
    I386_get_robust_list = 312,
    I386_fstatat64 = 300,
    I386_epoll_pwait = 319,
    I386_utimensat = 320,
    I386_timerfd_create = 322,
    I386_timerfd_settime = 325,
    I386_timerfd_gettime = 326,
    I386_eventfd2 = 328,
    I386_epoll_create1 = 329,
    I386_dup3 = 330,
    I386_pipe2 = 331,
    I386_prlimit64 = 340,
    I386_getrandom = 355,
    I386_socket = 359,
    I386_socketpair = 360,
    I386_bind = 361,
    I386_connect = 362,
    I386_listen = 363,
    I386_accept4 = 364,
    I386_getsockopt = 365,
    I386_setsockopt = 366,
    I386_getsockname = 367,
    I386_getpeername = 368,
    I386_sendto = 369,
    I386_sendmsg = 370,
    I386_recvfrom = 371,
    I386_recvmsg = 372,
    I386_shutdown = 373,
    I386_statx = 383,
    I386_rseq = 386,
    I386_clock_gettime64 = 403,
    I386_clock_getres_time64 = 406,
    I386_clock_nanosleep_time64 = 407,
    I386_timerfd_gettime64 = 410,
    I386_timerfd_settime64 = 411,
    I386_utimensat_time64 = 412,
    I386_pselect6_time64 = 413,
    I386_ppoll_time64 = 414,
    I386_rt_sigtimedwait_time64 = 421,
    I386_futex_time64 = 422,
    I386_clone3 = 435
};

/** @brief The calls socketcall(2) multiplexes (linux/net.h). */
enum {
    I386_SYS_SOCKET = 1,
    I386_SYS_BIND = 2,
    I386_SYS_CONNECT = 3,
    I386_SYS_LISTEN = 4,
    I386_SYS_ACCEPT = 5,
    I386_SYS_GETSOCKNAME = 6,
    I386_SYS_GETPEERNAME = 7,
    I386_SYS_SOCKETPAIR = 8,
    I386_SYS_SEND = 9,
    I386_SYS_RECV = 10,
    I386_SYS_SENDTO = 11,
    I386_SYS_RECVFROM = 12,
    I386_SYS_SHUTDOWN = 13,
    I386_SYS_SETSOCKOPT = 14,
    I386_SYS_GETSOCKOPT = 15,
    I386_SYS_SENDMSG = 16,
    I386_SYS_RECVMSG = 17,
    I386_SYS_ACCEPT4 = 18
};

/** @brief open flags x86 spells differently from the generic values (arch/x86/include/uapi/asm/fcntl.h). */
enum {
    I386_O_DIRECT = 040000,
    I386_O_LARGEFILE = 0100000,
    I386_O_DIRECTORY = 0200000,
    I386_O_NOFOLLOW = 0400000
};

/**
 * @brief GDT entries 12 to 14 are the TLS descriptors a 32-bit process sees on
 * an x86-64 kernel (GDT_ENTRY_TLS_MIN there; a 32-bit kernel numbers them 6
 * to 8), which is what the native runs the corpus is checked against give.
 * A user selector is entry * 8 + 3.
 */
enum { I386_TLS_MIN = 12, I386_TLS_COUNT = 3 };

/** @brief struct sigcontext of i386, 88 bytes (asm/sigcontext.h). */
enum {
    I386_SC_GS = 0,
    I386_SC_FS = 4,
    I386_SC_ES = 8,
    I386_SC_DS = 12,
    I386_SC_EDI = 16,
    I386_SC_ESI = 20,
    I386_SC_EBP = 24,
    I386_SC_ESP = 28,
    I386_SC_EBX = 32,
    I386_SC_EDX = 36,
    I386_SC_ECX = 40,
    I386_SC_EAX = 44,
    I386_SC_TRAPNO = 48,
    I386_SC_ERR = 52,
    I386_SC_EIP = 56,
    I386_SC_CS = 60,
    I386_SC_EFLAGS = 64,
    I386_SC_ESP_AT_SIGNAL = 68,
    I386_SC_SS = 72,
    I386_SC_FPSTATE = 76,
    I386_SC_OLDMASK = 80,
    I386_SC_CR2 = 84,
    I386_SIGCONTEXT_BYTES = 88
};

/** @brief struct ucontext of i386: flags, link, stack_t, sigcontext, sigmask (8 bytes). */
enum {
    I386_UC_FLAGS = 0,
    I386_UC_LINK = 4,
    I386_UC_STACK = 8,
    I386_UC_MCONTEXT = 20,
    I386_UC_SIGMASK = I386_UC_MCONTEXT + I386_SIGCONTEXT_BYTES,
    I386_UCONTEXT_BYTES = I386_UC_SIGMASK + 8
};

/** @brief struct _fpstate_32: the fsave-format head (112 bytes) then the 512-byte FXSAVE image. */
enum { I386_FPSTATE_BYTES = 112 + 512, I386_FPSTATE_MAGIC_OFFSET = 110 };

/** @brief The user-visible EFLAGS bits sigreturn restores (the kernel's FIX_EFLAGS). */
#define I386_EFLAGS_USER 0x00040dd5u

#endif
