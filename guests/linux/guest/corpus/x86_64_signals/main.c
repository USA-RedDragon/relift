/* The x86-64 rt signal frame: siginfo, ucontext registers, the FP state, mask, altstack, nesting, resethand, siglongjmp, a changed rax. */
#define _GNU_SOURCE
#include <setjmp.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <ucontext.h>
#include <unistd.h>

static volatile int hits, nested;
static sigjmp_buf env;
static char altstack[65536];

static void info_handler(int sig, siginfo_t *si, void *ctx)
{
    ucontext_t *uc = ctx;
    int local;
    printf("rt handler sig %d code %d from_self %d uid_ok %d\n", sig, si->si_code, si->si_pid == getpid(), si->si_uid == getuid());
    printf("  sp inside frame %d rip nonzero %d blocked_inside %d\n", (uintptr_t)&local < (uintptr_t)uc->uc_mcontext.gregs[REG_RSP] + 4096,
           uc->uc_mcontext.gregs[REG_RIP] != 0, sigismember(&uc->uc_sigmask, SIGUSR1) == 0);
    printf("  fpregs %d cs %d\n", uc->uc_mcontext.fpregs != NULL, (int)(uc->uc_mcontext.gregs[REG_CSGSFS] & 0xffff));
    sigset_t cur;
    sigprocmask(SIG_BLOCK, NULL, &cur);
    printf("  usr1 blocked now %d usr2 blocked now %d\n", sigismember(&cur, SIGUSR1), sigismember(&cur, SIGUSR2));
    hits++;
}

static void plain_handler(int sig)
{
    printf("plain handler sig %d\n", sig);
    hits++;
}

static void outer(int sig)
{
    printf("outer %d begins\n", sig);
    raise(SIGUSR2);
    printf("outer %d ends\n", sig);
}

static void inner(int sig)
{
    nested++;
    printf("inner %d runs after outer unblocks it? nested %d\n", sig, nested);
}

static void alt_handler(int sig)
{
    stack_t cur;
    sigaltstack(NULL, &cur);
    char probe;
    int on_alt = (char *)&probe >= altstack && (char *)&probe < altstack + sizeof altstack;
    printf("alt handler sig %d on_alt %d ss_flags %d\n", sig, on_alt, cur.ss_flags);
}

static void once(int sig)
{
    (void)sig;
    printf("resethand handler\n");
}

static void jump(int sig)
{
    (void)sig;
    siglongjmp(env, 5);
}

static volatile double fp_seen;

static void fp_handler(int sig, siginfo_t *si, void *ctx)
{
    (void)sig;
    (void)si;
    ucontext_t *uc = ctx;
    double d;
    memcpy(&d, &uc->uc_mcontext.fpregs->_xmm[3], 8);
    fp_seen = d;
    double nd = 99.5;
    memcpy(&uc->uc_mcontext.fpregs->_xmm[3], &nd, 8);
    uc->uc_mcontext.gregs[REG_RBX] = 0x777;
}

int main(void)
{
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = info_handler;
    sa.sa_flags = SA_SIGINFO;
    sigemptyset(&sa.sa_mask);
    sigaddset(&sa.sa_mask, SIGUSR2);
    sigaction(SIGUSR1, &sa, NULL);
    kill(getpid(), SIGUSR1);
    printf("after rt: hits %d\n", hits);

    signal(SIGUSR2, plain_handler);
    raise(SIGUSR2);
    printf("after plain: hits %d\n", hits);

    memset(&sa, 0, sizeof sa);
    sa.sa_handler = outer;
    sigemptyset(&sa.sa_mask);
    sigaddset(&sa.sa_mask, SIGUSR2);
    sigaction(SIGUSR1, &sa, NULL);
    signal(SIGUSR2, inner);
    raise(SIGUSR1);
    printf("after nesting\n");

    stack_t ss = { .ss_sp = altstack, .ss_size = sizeof altstack, .ss_flags = 0 };
    sigaltstack(&ss, NULL);
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = alt_handler;
    sa.sa_flags = SA_ONSTACK;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGUSR1, &sa, NULL);
    raise(SIGUSR1);

    memset(&sa, 0, sizeof sa);
    sa.sa_handler = once;
    sa.sa_flags = SA_RESETHAND;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGUSR2, &sa, NULL);
    raise(SIGUSR2);
    struct sigaction cur;
    sigaction(SIGUSR2, NULL, &cur);
    printf("resethand reset %d\n", cur.sa_handler == SIG_DFL);

    memset(&sa, 0, sizeof sa);
    sa.sa_handler = jump;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGUSR1, &sa, NULL);
    int v = sigsetjmp(env, 1);
    if (v == 0)
        raise(SIGUSR1);
    printf("siglongjmp returned %d\n", v);

    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = fp_handler;
    sa.sa_flags = SA_SIGINFO;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGUSR1, &sa, NULL);
    double before = 12.25, after = 0;
    long rbx_after = 0;
    __asm__ volatile("movsd %2, %%xmm3\n\t"
                     "movq $0x111, %%rbx\n\t"
                     "movq %3, %%rdi\n\t"
                     "movq $39, %%rax\n\t"
                     "syscall\n\t"
                     "movq %%rax, %%rdi\n\t"
                     "movq $62, %%rax\n\t"
                     "movq $10, %%rsi\n\t"
                     "syscall\n\t"
                     "movsd %%xmm3, %0\n\t"
                     "movq %%rbx, %1\n\t"
                     : "=m"(after), "=r"(rbx_after)
                     : "m"(before), "r"((long)0)
                     : "rax", "rbx", "rcx", "rdx", "rsi", "rdi", "r11", "xmm3", "memory");
    printf("fp seen %.2f after %.2f rbx %lx\n", fp_seen, after, rbx_after);
    return 3;
}
