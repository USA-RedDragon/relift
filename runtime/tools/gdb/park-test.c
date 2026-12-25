#include "core.h"
#include "gdbstub.h"
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <time.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <sys/wait.h>

static void before_call(long nr, ...);
#define syscall(...) (before_call(__VA_ARGS__), syscall(__VA_ARGS__))
#include "../../host/code_park.h"
#undef syscall

rl_ctx_common *rl_common(rl_ctx *c) { return (rl_ctx_common *)c; }
static const rl_cpu_desc cpu;
const rl_cpu_desc *rl_core_cpu(void) { return &cpu; }
const rl_cpu_desc *rl_ctx_cpu(const rl_ctx *c)
{
    (void)c;
    return &cpu;
}
void rl_fault_thread_init(void) {}
void rl_place_guest_thread(void) {}

static struct rl_thread parent, child;
static atomic_int ready, go, left, ran, done, blocked;
static int mode;
enum { CREATE, WAIT, EXIT, TIMEOUT };

static void child_body(struct rl_thread *t)
{
    (void)t;
    while (!done) {
        ran++;
        sched_yield();
    }
}


int __real_nanosleep(const struct timespec *, struct timespec *);
int __wrap_nanosleep(const struct timespec *req, struct timespec *rem)
{
    ready = 1;
    return __real_nanosleep(req, rem);
}

static void parent_body(struct rl_thread *t)
{
    (void)t;
    if (mode != CREATE) {
        sigset_t mask;
        sigemptyset(&mask);
        sigaddset(&mask, SIGRTMAX);
        assert(!pthread_sigmask(SIG_BLOCK, &mask, NULL));
    }
    if (mode == WAIT) {
        rl_sleep_ns(50000000);
        ran++;
        return;
    }
    ready = 1;
    while (!go)
        sched_yield();
    if (mode == CREATE) {
        assert(!rl_thread_spawn(&child, child_body));
        return;
    }
    if (mode == EXIT) {

        rl_thread_bind(NULL);
        left = 1;
    }
    while (!done)
        sched_yield();
}

static void before_call(long nr, ...)
{
    if (mode == CREATE && nr == SYS_futex && rl_thread_current() == &parent)
        blocked = 1;
    if (nr != SYS_tgkill || go || mode == WAIT)
        return;
    go = 1;
    if (mode == EXIT)
        while (!left)
            sched_yield();
    if (mode == CREATE) {

        while (!ran && !blocked)
            sched_yield();
        if (ran)
            rl_thread_join(&parent);
    }
}

static uint64_t translated(rl_ctx *ctx, uint8_t *mem)
{
    (void)ctx;
    (void)mem;
    ran++;
    return RL_OK;
}

static void *foreign(void *arg)
{
    (void)arg;

    rl_ctx_common ctx = { .thread = &child };
    rl_fn table[] = { translated };
    rl_dispatch_own((rl_ctx *)&ctx, table, 0, 1);
    rl_fn entry = rl_dispatch_find_ctx((rl_ctx *)&ctx, 0);
    ready = my_slot != NULL;
    while (!done)
        entry((rl_ctx *)&ctx, NULL);
    return NULL;
}

static void foreign_test(void)
{
    pthread_t thread;
    assert(!pthread_create(&thread, NULL, foreign, NULL));
    while (!ran)
        sched_yield();
    assert(rl_host_park());
    int before = ran;
    usleep(20000);
    int progress = ran - before;
    assert(rl_host_unpark());
    done = 1;
    assert(!pthread_join(thread, NULL));
    fprintf(stderr, "foreign: registered=%d calls while parked=%d\n", (int)ready, progress);
    assert(ready && !progress);
}

static void capacity_test(void)
{
    int fd[2];
    assert(pipe(fd) == 0);
    pid_t pid = fork();
    assert(pid >= 0);
    if (!pid) {
        close(fd[0]);
        assert(dup2(fd[1], STDERR_FILENO) == STDERR_FILENO);
        close(fd[1]);
        for (int i = 0; i < RL_PATCH_PEERS; i++)
            slots[i] = 1;
        done = 1;
        foreign(NULL);
        _exit(0);
    }
    close(fd[1]);
    int status;
    assert(waitpid(pid, &status, 0) == pid);
    char message[256] = { 0 };
    ssize_t n = read(fd[0], message, sizeof message - 1);
    close(fd[0]);
    fprintf(stderr, "registry full: status=%d message=%s\n", status, message);
    assert(WIFEXITED(status) && WEXITSTATUS(status) == 70);
    assert(n > 0 && strstr(message, "cannot register"));
}

static void fork_test(int exclusive)
{
    rl_thread_bind(&parent);
    assert(!rl_thread_spawn(&child, child_body));
    while (!ran)
        sched_yield();
    if (exclusive)
        assert(rl_host_park());
    pid_t pid = fork();
    assert(pid >= 0);
    if (!pid) {
        alarm(3);
        if (!exclusive)
            assert(rl_host_park() && rl_host_unpark());
        struct rl_thread helper = { 0 };
        ran = 0;
        assert(!rl_thread_spawn(&helper, child_body));
        while (!ran)
            sched_yield();
        assert(my_slot && *my_slot == (int)syscall(SYS_gettid));
        assert(rl_host_park() && rl_host_unpark());
        done = 1;
        rl_thread_join(&helper);
        _exit(0);
    }
    if (exclusive)
        assert(rl_host_unpark());
    done = 1;
    rl_thread_join(&child);
    int status;
    assert(waitpid(pid, &status, 0) == pid);
    fprintf(stderr, "fork: exclusive=%d child status=%d\n", exclusive, status);
    assert(WIFEXITED(status) && !WEXITSTATUS(status));
    assert(rl_host_park() && rl_host_unpark());
    rl_thread_bind(NULL);
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    alarm(6);
    if (!strcmp(argv[1], "capacity")) {
        capacity_test();
        return 0;
    }
    if (!strcmp(argv[1], "fork") || !strcmp(argv[1], "fork-exclusive")) {
        fork_test(!strcmp(argv[1], "fork-exclusive"));
        return 0;
    }
    if (!strcmp(argv[1], "foreign")) {
        foreign_test();
        return 0;
    }
    mode = !strcmp(argv[1], "create") ? CREATE : !strcmp(argv[1], "wait") ? WAIT :
           !strcmp(argv[1], "exit") ? EXIT : TIMEOUT;
    if (mode == TIMEOUT) {
        assert(!rl_thread_spawn(&child, child_body));
        while (!ran)
            sched_yield();
    }
    assert(!rl_thread_spawn(&parent, parent_body));
    while (!ready)
        sched_yield();
    int ok = rl_host_park();
    if (mode == WAIT)
        usleep(100000);
    for (int i = 0; i < 100; i++)
        sched_yield();
    int during = ran;
    if (ok)
        assert(rl_host_unpark());
    if (mode == CREATE || mode == WAIT)
        while (!ran)
            sched_yield();
    if (mode == TIMEOUT)
        while (ran == during)
            sched_yield();
    done = 1;
    rl_thread_join(&parent);
    rl_thread_join(&child);
    fprintf(stderr, "%s: parked=%d ran before resume=%d after=%d left=%d\n", argv[1], ok, during, (int)ran, (int)left);
    assert(ok == (mode != TIMEOUT) && (mode == TIMEOUT || !during));
    assert(mode != EXIT || left);
    assert(rl_host_park() && rl_host_unpark());
}
