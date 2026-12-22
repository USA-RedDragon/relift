#include "native.c"

#include <assert.h>
#include <stdarg.h>

static long filter_result;
static volatile sig_atomic_t chained;
static bool simulating_signal;
static unsigned reports;

long __wrap_syscall(long number, ...);
long __wrap_syscall(long number, ...)
{
    if (number == SYS_gettid)
        return 1;
    assert(number == SYS_seccomp);
    return filter_result;
}

int __wrap_prctl(int option, ...);
int __wrap_prctl(int option, ...)
{
    assert(option == PR_SET_NO_NEW_PRIVS);
    return 0;
}

void rl_arm64_native_leave(void) { assert(0); }
void rl_arm64_native_sigresume(void) { assert(0); }
void rl_preempt(rl_ctx *c) { (void)c; assert(0); }

int rl_guest_fatal(rl_ctx *c, const char *tag, const char *fmt, ...)
{
    assert(!simulating_signal && "fatal reporting must run after leaving guest state");
    assert(!strcmp(tag, "native") && strstr(fmt, "host system call %d"));
    va_list ap;
    va_start(ap, fmt);
    assert(va_arg(ap, int) == 172);
    assert(va_arg(ap, unsigned long long) == 0x1000);
    va_end(ap);
    assert(c->pc == 0x1000);
    reports++;
    return RL_PENDING;
}

uint64_t rl_arm64_native_run(rl_ctx *c, rl_native_thread *nt, uint64_t target)
{
    assert(nt->c == c && target == 0x1000);
    nt->in_guest = 1;
    ucontext_t uv = {0};
    uv.uc_mcontext.pc = target + 4;
    siginfo_t si = {.si_code = SYS_SECCOMP, .si_syscall = 172};
    simulating_signal = true;
    on_sys(SIGSYS, &si, &uv);
    simulating_signal = false;
    assert(uv.uc_mcontext.pc == (uintptr_t)rl_arm64_native_leave);
    assert(!nt->in_guest);
    return nt->leave;
}

static void check_deferred_report(void)
{
    g_code[0].lo = 0x1000;
    g_code[0].hi = 0x2000;
    g_ncode = 1;
    rl_ctx c = {.pc = 0x1000};
    assert(rl_arm64_native_enter(&c, NULL) == RL_PENDING);
    assert(reports == 1);
}

static void predecessor(int sig)
{
    if (sig == SIGSYS)
        chained++;
}

static void check_guard_disposition(void)
{
    struct sigaction sa = {.sa_handler = predecessor}, actual;
    assert(sigemptyset(&sa.sa_mask) == 0);
    assert(sigaction(SIGSYS, &sa, NULL) == 0);

    filter_result = -1;
    assert(rl_arm64_native_guard(0x1000, 0x2000) == -1);
    assert(sigaction(SIGSYS, NULL, &actual) == 0);
    assert(!(actual.sa_flags & SA_SIGINFO) && actual.sa_handler == predecessor);

    filter_result = 0;
    assert(rl_arm64_native_guard(0x1000, 0x2000) == 0);
    assert(rl_arm64_native_guard(0x2000, 0x3000) == 0);
    filter_result = 123;
    assert(rl_arm64_native_guard(0x3000, 0x4000) == -1);
    assert(raise(SIGSYS) == 0);
    assert(chained == 1);
}

int main(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "report"))
        check_deferred_report();
    else
        check_guard_disposition();
    return 0;
}
