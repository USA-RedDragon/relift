#include "gdbtrap.h"
#include "gdbstub.h"
#include "../../../host/code_threads.h"

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <sys/wait.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <time.h>

typedef void (*entry)(void);
static uint8_t *code;
static atomic_bool done;
static atomic_uint runs[2];

#if defined(__linux__)

static volatile sig_atomic_t delay_patch;
static void delay_handler(int sig)
{
    (void)sig;
    struct timespec left = { 2, 100000000 };
    while (nanosleep(&left, &left) && errno == EINTR) {}
    delay_patch = 0;
}

int __real_open(const char *path, int flags, ...);
int __wrap_open(const char *path, int flags, ...)
{
    assert(!(flags & O_CREAT));
    if (delay_patch && !strcmp(path, "/proc/self/task"))
        assert(!raise(SIGUSR1));
    return __real_open(path, flags);
}

static void deadline_test(const void *body, size_t len)
{
    assert(signal(SIGUSR1, delay_handler) != SIG_ERR);
    delay_patch = 1;
    uint32_t saved = 123;
    bool ok = rl_gdbtrap_try_arm(code, &saved);
    fprintf(stderr, "delayed patch: success=%d saved=%u changed=%d\n", ok, saved, !!memcmp(code, body, len));
    assert(!delay_patch && !ok && saved == 123 && !memcmp(code, body, len));
    unsigned before = runs[1];
    while (runs[1] == before)
        sched_yield();
}


int __real_mprotect(void *addr, size_t len, int prot);
int __wrap_mprotect(void *addr, size_t len, int prot)
{
    assert(!((prot & PROT_WRITE) && (prot & PROT_EXEC)));
    int rc = __real_mprotect(addr, len, prot);
    if (addr == code && !(prot & PROT_EXEC))
        sched_yield();
    return rc;
}


static int report_fd = -1;
void *__real_mremap(void *from, size_t size, size_t new_size, int flags, ...);
void *__wrap_mremap(void *from, size_t size, size_t new_size, int flags, ...)
{
    va_list ap;
    va_start(ap, flags);
    void *to = va_arg(ap, void *);
    va_end(ap);
    if (report_fd < 0)
        return __real_mremap(from, size, new_size, flags, to);
    unsigned before = atomic_load(&runs[0]);
    assert(to == code && munmap(to, size) == 0);
    assert(write(report_fd, "u", 1) == 1);
    for (int i = 0; i < 100; ++i)
        sched_yield();
    assert(before == atomic_load(&runs[0]));
    return MAP_FAILED;
}


static atomic_bool blocked, release_peer;
static void *block_signal(void *arg)
{
    (void)arg;
    sigset_t mask;
    sigemptyset(&mask);
    sigaddset(&mask, SIGRTMAX);
    assert(!pthread_sigmask(SIG_BLOCK, &mask, NULL));
    rl_code_bind(1);
    blocked = true;
    while (!release_peer)
        sched_yield();
    rl_code_bind(0);
    return NULL;
}

static uint32_t original;
static atomic_uint hits, rearms;
void rl_fault_set_debug_hook(rl_fault_debug_hook *hook) { (void)hook; }
static int at(const uint8_t *pc) { return pc == code; }
static bool hit(int slot, rl_ctx *c)
{
    (void)c;
    assert(slot == 1);
    atomic_fetch_add(&hits, 1);
    return true;
}
static uint32_t orig(int slot) { (void)slot; return original; }
static void rearm(int slot)
{
    assert(slot == 1);
    rl_gdbtrap_arm(code);
    atomic_fetch_add(&rearms, 1);
}
static const rl_gdbtrap_hooks hooks = { .break_at = at, .break_hit = hit, .break_orig = orig, .break_rearm = rearm };
#endif

static void *runner(void *arg)
{

#if defined(__linux__)
    if (report_fd < 0)
#endif
        rl_code_bind(1);
    atomic_uint *count = arg;
    while (!atomic_load(&done)) {
        ((entry)(void *)(code + 64))();
        if (!(atomic_fetch_add(count, 1) % 1024))
            sched_yield();
    }
    rl_code_bind(0);
    return NULL;
}

int main(void)
{
    size_t page = (size_t)sysconf(_SC_PAGESIZE);
    code = mmap(NULL, page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    assert(code != MAP_FAILED);

#if defined(__aarch64__)
    const uint32_t body[] = { 0xd503201f, 0xd65f03c0 };
#else
    const uint8_t body[] = { 0x90, 0xc3 };
#endif
    memcpy(code, body, sizeof body);
    memcpy(code + 64, body, sizeof body);
    __builtin___clear_cache((char *)code, (char *)code + page);
    assert(mprotect(code, page, PROT_READ | PROT_EXEC) == 0);
#if defined(__linux__)
    assert(rl_gdbtrap_install(&hooks));
    for (int full = 0; full <= 1; full++) {
        int fd[2], err[2];
        assert(pipe(fd) == 0 && pipe(err) == 0);
        pid_t child = fork();
        assert(child >= 0);
        if (!child) {
            close(fd[0]);
            close(err[0]);
            assert(dup2(err[1], STDERR_FILENO) == STDERR_FILENO);
            close(err[1]);
            if (full) {
                int flags = fcntl(STDERR_FILENO, F_GETFL);
                assert(flags >= 0 && fcntl(STDERR_FILENO, F_SETFL, flags | O_NONBLOCK) == 0);
                char fill[4096] = {0};
                while (write(STDERR_FILENO, fill, sizeof fill) > 0) {}
                assert(errno == EAGAIN);
                assert(fcntl(STDERR_FILENO, F_SETFL, flags) == 0);
            }
            ualarm(500000, 0);
            report_fd = fd[1];
            pthread_t worker;
            assert(pthread_create(&worker, NULL, runner, &runs[0]) == 0);
            while (!atomic_load(&runs[0]))
                sched_yield();
            rl_gdbtrap_arm(code);
            _exit(1);
        }
        close(fd[1]);
        close(err[1]);
        char marker;
        int status;
        assert(read(fd[0], &marker, 1) == 1 && marker == 'u');
        close(fd[0]);
        assert(waitpid(child, &status, 0) == child);
        fprintf(stderr, "post-unmap failure (full stderr=%d): child signal %d, exit %d\n", full,
                WIFSIGNALED(status) ? WTERMSIG(status) : 0, WIFEXITED(status) ? WEXITSTATUS(status) : -1);
        assert(WIFEXITED(status) && WEXITSTATUS(status) == 70);
        if (!full) {
            char message[256] = {0};
            assert(read(err[0], message, sizeof message - 1) > 0);
            assert(strstr(message, "replace host code"));
        }
        close(err[0]);
    }
#endif
    pthread_t threads[2];
    for (int i = 0; i < 2; ++i)
        assert(pthread_create(&threads[i], NULL, runner, &runs[i]) == 0);
    while (!atomic_load(&runs[0]) || !atomic_load(&runs[1]))
        sched_yield();
    unsigned start[] = { atomic_load(&runs[0]), atomic_load(&runs[1]) };
#if defined(__linux__)
    deadline_test(body, sizeof body);
    pthread_t peer;
    assert(!pthread_create(&peer, NULL, block_signal, NULL));
    while (!blocked)
        sched_yield();
    uint32_t untouched = 123;
    assert(!rl_gdbtrap_try_arm(code, &untouched));
    assert(untouched == 123 && !memcmp(code, body, sizeof body));
    release_peer = true;
    assert(!pthread_join(peer, NULL));
#endif
    for (int i = 0; i < 1000; ++i) {
        uint32_t saved = rl_gdbtrap_arm(code);
        assert(memcmp(code, body, sizeof body) != 0);
#if defined(__linux__)
        original = saved;
        ((entry)(void *)code)();
        assert(atomic_load(&hits) == (unsigned)i + 1 && atomic_load(&rearms) == (unsigned)i + 1);
#endif
        rl_gdbtrap_disarm(code, saved);
        assert(!memcmp(code, body, sizeof body));
        if (i % 32 == 0)
            sched_yield();
    }
    atomic_store(&done, true);
    for (int i = 0; i < 2; ++i) {
        assert(pthread_join(threads[i], NULL) == 0);
        assert(atomic_load(&runs[i]) > start[i]);
        printf("worker %d: %u calls during 1000 insert/remove pairs\n", i, atomic_load(&runs[i]) - start[i]);
    }
    return munmap(code, page);
}
