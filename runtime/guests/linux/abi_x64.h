/**
 * @file abi_x64.h
 * @brief Linux x86-64 kernel ABI values that differ from the generic ones in
 * abi.h: system call numbers (asm/unistd_64.h), the open flags x86 spells
 * differently from arm64, arch_prctl codes, and the layouts of the signal
 * frame (asm/sigcontext.h, asm/ucontext.h, asm/sigframe.h) and of struct
 * stat (asm/stat.h).
 */
#ifndef RL_LINUX_ABI_X64_H
#define RL_LINUX_ABI_X64_H

#include <stdint.h>

/** @brief x86-64 system call numbers. */
enum rl_x64_nr {
    X64_read = 0,
    X64_write = 1,
    X64_open = 2,
    X64_close = 3,
    X64_stat = 4,
    X64_fstat = 5,
    X64_lstat = 6,
    X64_poll = 7,
    X64_lseek = 8,
    X64_mmap = 9,
    X64_mprotect = 10,
    X64_munmap = 11,
    X64_brk = 12,
    X64_rt_sigaction = 13,
    X64_rt_sigprocmask = 14,
    X64_rt_sigreturn = 15,
    X64_ioctl = 16,
    X64_pread64 = 17,
    X64_pwrite64 = 18,
    X64_readv = 19,
    X64_writev = 20,
    X64_access = 21,
    X64_pipe = 22,
    X64_sched_yield = 24,
    X64_mremap = 25,
    X64_madvise = 28,
    X64_dup = 32,
    X64_dup2 = 33,
    X64_pause = 34,
    X64_nanosleep = 35,
    X64_getitimer = 36,
    X64_setitimer = 38,
    X64_getpid = 39,
    X64_socket = 41,
    X64_connect = 42,
    X64_accept = 43,
    X64_sendto = 44,
    X64_recvfrom = 45,
    X64_sendmsg = 46,
    X64_recvmsg = 47,
    X64_shutdown = 48,
    X64_bind = 49,
    X64_listen = 50,
    X64_getsockname = 51,
    X64_getpeername = 52,
    X64_socketpair = 53,
    X64_setsockopt = 54,
    X64_getsockopt = 55,
    X64_clone = 56,
    X64_fork = 57,
    X64_vfork = 58,
    X64_execve = 59,
    X64_execveat = 322,
    X64_exit = 60,
    X64_wait4 = 61,
    X64_kill = 62,
    X64_uname = 63,
    X64_fcntl = 72,
    X64_fsync = 74,
    X64_fdatasync = 75,
    X64_ftruncate = 77,
    X64_getcwd = 79,
    X64_chdir = 80,
    X64_rename = 82,
    X64_mkdir = 83,
    X64_rmdir = 84,
    X64_unlink = 87,
    X64_readlink = 89,
    X64_chmod = 90,
    X64_umask = 95,
    X64_gettimeofday = 96,
    X64_getrlimit = 97,
    X64_getrusage = 98,
    X64_sysinfo = 99,
    X64_times = 100,
    X64_getuid = 102,
    X64_getgid = 104,
    X64_geteuid = 107,
    X64_getegid = 108,
    X64_getppid = 110,
    X64_getresuid = 118,
    X64_getresgid = 120,
    X64_rt_sigpending = 127,
    X64_rt_sigtimedwait = 128,
    X64_rt_sigsuspend = 130,
    X64_sigaltstack = 131,
    X64_sched_getscheduler = 145,
    X64_prctl = 157,
    X64_seccomp = 317,
    X64_ptrace = 101,
    X64_arch_prctl = 158,
    X64_setrlimit = 160,
    X64_gettid = 186,
    X64_tkill = 200,
    X64_time = 201,
    X64_futex = 202,
    X64_futex_waitv = 449,
    X64_futex_wake = 454,
    X64_futex_wait = 455,
    X64_futex_requeue = 456,
    X64_sched_getaffinity = 204,
    X64_getdents64 = 217,
    X64_set_tid_address = 218,
    X64_clock_gettime = 228,
    X64_clock_getres = 229,
    X64_clock_nanosleep = 230,
    X64_exit_group = 231,
    X64_epoll_wait = 232,
    X64_epoll_ctl = 233,
    X64_tgkill = 234,
    X64_inotify_add_watch = 254,
    X64_inotify_rm_watch = 255,
    X64_openat = 257,
    X64_mkdirat = 258,
    X64_newfstatat = 262,
    X64_unlinkat = 263,
    X64_renameat = 264,
    X64_readlinkat = 267,
    X64_fchmodat = 268,
    X64_faccessat = 269,
    X64_pselect6 = 270,
    X64_ppoll = 271,
    X64_set_robust_list = 273,
    X64_get_robust_list = 274,
    X64_utimensat = 280,
    X64_epoll_pwait = 281,
    X64_timerfd_create = 283,
    X64_timerfd_settime = 286,
    X64_timerfd_gettime = 287,
    X64_accept4 = 288,
    X64_eventfd2 = 290,
    X64_epoll_create1 = 291,
    X64_dup3 = 292,
    X64_pipe2 = 293,
    X64_inotify_init1 = 294,
    X64_prlimit64 = 302,
    X64_getrandom = 318,
    X64_statx = 332,
    X64_rseq = 334,
    X64_clone3 = 435,
};

/** @brief open flags x86 spells differently from the arm64 values abi.h holds (the asm-generic fcntl.h values). */
enum {
    X64_O_DIRECT = 040000,
    X64_O_LARGEFILE = 0100000,
    X64_O_DIRECTORY = 0200000,
    X64_O_NOFOLLOW = 0400000
};

/** @brief arch_prctl codes (asm/prctl.h). */
enum {
    X64_ARCH_SET_GS = 0x1001,
    X64_ARCH_SET_FS = 0x1002,
    X64_ARCH_GET_FS = 0x1003,
    X64_ARCH_GET_GS = 0x1004,
    X64_ARCH_GET_CPUID = 0x1011,
    X64_ARCH_SET_CPUID = 0x1012
};

/** @brief The auxiliary vector entry that names the vDSO's ELF header. */
#define X64_AT_SYSINFO_EHDR 33

/** @brief struct sigcontext of x86-64, 256 bytes (asm/sigcontext.h): the general registers in the kernel's order. */
enum {
    X64_SC_R8 = 0,
    X64_SC_R9 = 8,
    X64_SC_R10 = 16,
    X64_SC_R11 = 24,
    X64_SC_R12 = 32,
    X64_SC_R13 = 40,
    X64_SC_R14 = 48,
    X64_SC_R15 = 56,
    X64_SC_RDI = 64,
    X64_SC_RSI = 72,
    X64_SC_RBP = 80,
    X64_SC_RBX = 88,
    X64_SC_RDX = 96,
    X64_SC_RAX = 104,
    X64_SC_RCX = 112,
    X64_SC_RSP = 120,
    X64_SC_RIP = 128,
    X64_SC_EFLAGS = 136,
    X64_SC_CS = 144,
    X64_SC_GS = 146,
    X64_SC_FS = 148,
    X64_SC_SS = 150,
    X64_SC_ERR = 152,
    X64_SC_TRAPNO = 160,
    X64_SC_OLDMASK = 168,
    X64_SC_CR2 = 176,
    X64_SC_FPSTATE = 184,
    X64_SIGCONTEXT_BYTES = 256
};

/** @brief struct ucontext of x86-64: flags, link, stack_t (24 bytes), sigcontext, sigmask (8 bytes). */
enum {
    X64_UC_FLAGS = 0,
    X64_UC_LINK = 8,
    X64_UC_STACK = 16,
    X64_UC_MCONTEXT = 40,
    X64_UC_SIGMASK = X64_UC_MCONTEXT + X64_SIGCONTEXT_BYTES,
    X64_UCONTEXT_BYTES = X64_UC_SIGMASK + 8
};

/** @brief uc_flags the kernel sets (asm/ucontext.h): the frame carries an XSAVE area, and its SS is the real one. */
enum { X64_UC_FP_XSTATE = 1, X64_UC_SIGCONTEXT_SS = 2 };

/**
 * @brief struct rt_sigframe: the return address (the restorer) at the stack
 * pointer on handler entry, then the ucontext, then the siginfo; the
 * floating point state follows at a 64-byte boundary.
 */
enum { X64_FRAME_UC = 8, X64_FRAME_INFO = X64_FRAME_UC + X64_UCONTEXT_BYTES, X64_FRAME_BYTES = X64_FRAME_INFO + 128 };

/** @brief The kernel skips this many bytes below the interrupted stack pointer (the System V red zone). */
#define X64_REDZONE 128

/** @brief The user-visible RFLAGS bits sigreturn restores (the kernel's FIX_EFLAGS). */
#define X64_EFLAGS_USER 0x00040dd5u

/** @brief The XSAVE area a frame carries: the 512-byte legacy region, the 64-byte header, then the AVX component. */
enum {
    X64_XSAVE_HEADER = 512,
    X64_XSAVE_YMMH = 576,
    X64_XSAVE_SSE_BYTES = 512,
    X64_XSAVE_AVX_BYTES = X64_XSAVE_YMMH + 256,
    X64_FX_SW_RESERVED = 464,
    X64_FP_XSTATE_MAGIC1 = 0x46505853,
    X64_FP_XSTATE_MAGIC2 = 0x46505845
};

/** @brief struct stat of x86-64 (asm/stat.h), 144 bytes. */
enum { X64_STAT_BYTES = 144 };

#endif
