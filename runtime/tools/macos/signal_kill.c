#include <signal.h>
#include <stdio.h>
#include <unistd.h>
#include <ucontext.h>

static volatile sig_atomic_t called;
static volatile sig_atomic_t info_ok;
static volatile sig_atomic_t context_ok;
static volatile sig_atomic_t expected_pid;

static void handle(int sig, siginfo_t *info, void *context)
{
    ucontext_t *uc = context;
    called = sig;
    info_ok = info && info->si_signo == sig && info->si_pid == expected_pid;
    context_ok = uc && uc->uc_mcontext && uc->uc_mcsize >= sizeof(*uc->uc_mcontext);
}

int main(void)
{
    struct sigaction sa = { .sa_sigaction = handle, .sa_flags = SA_SIGINFO };
    sigemptyset(&sa.sa_mask);
    expected_pid = getpid();
    if (sigaction(SIGUSR1, &sa, NULL))
        return 2;
    int rc = kill(expected_pid, SIGUSR1);
    printf("kill=%d handler=%d info=%d context=%d\n", rc, called, info_ok, context_ok);
    return rc != 0 || called != SIGUSR1 || !info_ok || !context_ok;
}
