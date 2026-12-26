/**
 * @file die.c
 * @brief How a macOS process is ended by the kernel rather than by exit: by a signal, the way the Mac ends it, so the
 * parent sees the same wait status. BRK #0xB000 to #0xBFFF is the range xnu reserves for system libraries' fatal traps
 * (user_brk_descriptors in osfmk/arm64/sleh.c): the kernel kills the process with SIGKILL, even with a SIGTRAP handler
 * installed (runtime/tools/macos/brkcap.c, macOS 26.4.1: status 0x9; BRK #0x1, #0xafff, #0xc000, #0xc471 give SIGTRAP).
 * The Mac writes no core (the default core limit is 0), so neither does the layer: the wait status carries no core bit,
 * which on Linux takes PR_SET_DUMPABLE too, since a core_pattern pipe ignores RLIMIT_CORE. Any other BRK is raised as
 * EXC_BREAKPOINT (mach_exc.c).
 */
#include "mac_priv.h"
#include "mach_ipc.h"

#include <stdio.h>
#if defined(_WIN32)
#include <relift/finish.h>
#else
#include <signal.h>
#include <sys/resource.h>
#if defined(__linux__)
#include <sys/prctl.h>
#endif
#endif

/** @brief The first and last BRK immediates xnu kills for. */
#define BRK_FATAL_FIRST 0xB000u
#define BRK_FATAL_LAST 0xBFFFu

void mac_die_by_signal(int sig)
{
#if defined(_WIN32)
    rl_finish_exit(128u + (unsigned)sig);
#else
    fflush(stdout);
    fflush(stderr);
    struct rlimit no_core = { 0, 0 };
    setrlimit(RLIMIT_CORE, &no_core);
#if defined(__linux__)
    prctl(PR_SET_DUMPABLE, 0, 0, 0, 0);
#endif
    signal(sig, SIG_DFL);
    sigset_t set;
    sigemptyset(&set);
    sigaddset(&set, sig);
    pthread_sigmask(SIG_UNBLOCK, &set, NULL);
    raise(sig);
#endif
}

int mac_brk(rl_ctx *c, uint8_t *mem, uint32_t imm)
{
    (void)mem;
#if !defined(RL_MAC_X64)
    if (imm < BRK_FATAL_FIRST || imm > BRK_FATAL_LAST)
        return mac_breakpoint(c, imm);
#else
    (void)c;
    if (imm < BRK_FATAL_FIRST || imm > BRK_FATAL_LAST)
        return -1;
#endif
    if (rl_cfg()->trace_os)
        rl_log(RL_LOG_INFO, "macos", "BRK #0x%x: xnu kills the process (SIGKILL)", imm);
    mac_die_by_signal(MAC_SIGKILL);
    return -1;
}
