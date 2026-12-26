/**
 * @file bsd_b_oracle.c
 * @brief Runs bsd_b_cases.h's scenarios against the Mac's own kernel: the calls are raw `svc #0x80` (arm64) or
 * `syscall` (x86_64) with the BSD number, so the expectations are checked against xnu itself. Build and run on a Mac:
 * cc -O1 -o bsd_b_oracle bsd_b_oracle.c && ./bsd_b_oracle (exit 0 when every expectation holds).
 */
#include "../bsd_b_cases.h"

#include <dispatch/dispatch.h>
#include <pthread.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#if defined(__aarch64__)
#define BT_NATIVE_DEADLINE true
#define BT_NATIVE_THREADS true
#else
#define BT_NATIVE_DEADLINE false
#define BT_NATIVE_THREADS false
#endif

static int64_t raw(uint32_t nr, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5)
{
#if defined(__aarch64__)
    register uint64_t x0 __asm__("x0") = a0, x1 __asm__("x1") = a1, x2 __asm__("x2") = a2, x3 __asm__("x3") = a3;
    register uint64_t x4 __asm__("x4") = a4, x5 __asm__("x5") = a5, x16 __asm__("x16") = nr;
    uint64_t carry;
    __asm__ volatile("svc #0x80\n\tcset %1, cs" : "+r"(x0), "=r"(carry), "+r"(x1) : "r"(x2), "r"(x3), "r"(x4), "r"(x5), "r"(x16)
                     : "memory", "cc");
    return carry ? -(int64_t)x0 : (int64_t)x0;
#else
    uint64_t rax = 0x2000000u | nr, rdx = a2;
    uint8_t carry;
    register uint64_t r10 __asm__("r10") = a3, r8 __asm__("r8") = a4, r9 __asm__("r9") = a5;
    __asm__ volatile("syscall\n\tsetc %1" : "+a"(rax), "=r"(carry), "+d"(rdx) : "D"(a0), "S"(a1), "r"(r10), "r"(r8), "r"(r9)
                     : "rcx", "r11", "memory", "cc");
    return carry ? -(int64_t)rax : (int64_t)rax;
#endif
}

static int64_t raw8(uint32_t nr, const uint64_t a[8])
{
#if defined(__aarch64__)
    register uint64_t x0 __asm__("x0") = a[0], x1 __asm__("x1") = a[1], x2 __asm__("x2") = a[2], x3 __asm__("x3") = a[3];
    register uint64_t x4 __asm__("x4") = a[4], x5 __asm__("x5") = a[5], x6 __asm__("x6") = a[6], x7 __asm__("x7") = a[7];
    register uint64_t x16 __asm__("x16") = nr;
    uint64_t carry;
    __asm__ volatile("svc #0x80\n\tcset %1, cs"
                     : "+r"(x0), "=r"(carry), "+r"(x1)
                     : "r"(x2), "r"(x3), "r"(x4), "r"(x5), "r"(x6), "r"(x7), "r"(x16)
                     : "memory", "cc");
    return carry ? -(int64_t)x0 : (int64_t)x0;
#else
    uint64_t rax = 0x2000000u | nr, rdx = a[2], s6 = a[6], s7 = a[7];
    uint8_t carry;
    register uint64_t r10 __asm__("r10") = a[3], r8 __asm__("r8") = a[4], r9 __asm__("r9") = a[5];
    __asm__ volatile("sub $256, %%rsp\n\tmov %[s6], 8(%%rsp)\n\tmov %[s7], 16(%%rsp)\n\tsyscall\n\tsetc %1\n\t"
                     "add $256, %%rsp"
                     : "+a"(rax), "=r"(carry), "+d"(rdx)
                     : "D"(a[0]), "S"(a[1]), "r"(r10), "r"(r8), "r"(r9), [s6] "r"(s6), [s7] "r"(s7)
                     : "rcx", "r11", "memory", "cc");
    return carry ? -(int64_t)rax : (int64_t)rax;
#endif
}

static uint64_t trap(uint32_t nr, uint64_t a0)
{
#if defined(__aarch64__)
    register uint64_t x0 __asm__("x0") = a0, x16 __asm__("x16") = (uint64_t)-(int64_t)nr;
    __asm__ volatile("svc #0x80" : "+r"(x0) : "r"(x16) : "x1", "memory", "cc");
    return x0;
#else
    uint64_t rax = 0x1000000u | nr;
    __asm__ volatile("syscall" : "+a"(rax) : "D"(a0) : "rcx", "r11", "rdx", "memory", "cc");
    return rax;
#endif
}

typedef struct start {
    void (*fn)(void *);
    void *arg;
} start;

static pthread_t g_threads[128];
static int g_nthreads;

static void *run(void *p)
{
    start s = *(start *)p;
    free(p);
    s.fn(s.arg);
    return NULL;
}

static int spawn(void (*fn)(void *), void *arg)
{
    start *s = malloc(sizeof *s);
    s->fn = fn;
    s->arg = arg;
    int h = g_nthreads++;
    return pthread_create(&g_threads[h], NULL, run, s) == 0 ? h : -1;
}

static void join(int h) { pthread_join(g_threads[h], NULL); }

static uint32_t self_port(void) { return (uint32_t)trap(27, 0); }

static void *ptr(uint64_t at) { return (void *)(uintptr_t)at; }

static void nap(void) { usleep(1000); }

static void wq_run(void (*fn)(void *), void *arg)
{
    dispatch_group_t g = dispatch_group_create();
    dispatch_group_async_f(g, dispatch_get_global_queue(QOS_CLASS_DEFAULT, 0), arg, fn);
    dispatch_group_wait(g, DISPATCH_TIME_FOREVER);
    dispatch_release(g);
}

static uint64_t trap8(uint32_t nr, const uint64_t a[8])
{
#if defined(__aarch64__)
    register uint64_t x0 __asm__("x0") = a[0], x1 __asm__("x1") = a[1], x2 __asm__("x2") = a[2], x3 __asm__("x3") = a[3];
    register uint64_t x4 __asm__("x4") = a[4], x5 __asm__("x5") = a[5], x6 __asm__("x6") = a[6], x7 __asm__("x7") = a[7];
    register uint64_t x16 __asm__("x16") = (uint64_t)-(int64_t)nr;
    __asm__ volatile("svc #0x80" : "+r"(x0), "+r"(x1) : "r"(x2), "r"(x3), "r"(x4), "r"(x5), "r"(x6), "r"(x7), "r"(x16)
                     : "memory", "cc");
    return x0;
#else
    uint64_t rax = 0x1000000u | nr, rdx = a[2], s6 = a[6], s7 = a[7];
    register uint64_t r10 __asm__("r10") = a[3], r8 __asm__("r8") = a[4], r9 __asm__("r9") = a[5];
    __asm__ volatile("sub $256, %%rsp\n\tmov %[s6], 8(%%rsp)\n\tmov %[s7], 16(%%rsp)\n\tsyscall\n\tadd $256, %%rsp"
                     : "+a"(rax), "+d"(rdx)
                     : "D"(a[0]), "S"(a[1]), "r"(r10), "r"(r8), "r"(r9), [s6] "r"(s6), [s7] "r"(s7)
                     : "rcx", "r11", "memory", "cc");
    return rax;
#endif
}

static int pair(bool sock, int64_t fds[2])
{
    int f[2];
    if ((sock ? socketpair(AF_UNIX, SOCK_STREAM, 0, f) : pipe(f)) != 0)
        return -1;
    fds[0] = f[0];
    fds[1] = f[1];
    return 0;
}

static int64_t child(int code, int ms)
{
    pid_t p = fork();
    if (p == 0) {
        usleep((useconds_t)ms * 1000);
        _exit(code);
    }
    return p;
}

static void reap(int64_t pid) { waitpid((pid_t)pid, NULL, 0); }

typedef struct osrc {
    dispatch_source_t ds;
    dispatch_semaphore_t gone;
    void (*fn)(void *, int64_t);
    void *arg;
    int rfd, wfd;
} osrc;

static osrc g_srcs[64];
static int g_nsrcs;
static dispatch_workloop_t g_wls[16];
static int g_nwls;

static int64_t src_on(dispatch_queue_t q, int fd, int wfd, void (*fn)(void *, int64_t), void *arg)
{
    if (g_nsrcs >= 64)
        return -1;
    int h = g_nsrcs++;
    osrc *s = &g_srcs[h];
    s->fn = fn;
    s->arg = arg;
    s->rfd = fd;
    s->wfd = wfd;
    s->gone = dispatch_semaphore_create(0);
    s->ds = dispatch_source_create(DISPATCH_SOURCE_TYPE_READ, (uintptr_t)fd, 0, q);
    dispatch_source_set_event_handler(s->ds, ^{
        int64_t n = (int64_t)dispatch_source_get_data(s->ds);
        if (s->wfd >= 0) {
            char b[8];
            read(s->rfd, b, 1);
        }
        s->fn(s->arg, n);
    });
    dispatch_source_set_cancel_handler(s->ds, ^{
        dispatch_semaphore_signal(s->gone);
    });
    dispatch_activate(s->ds);
    return h;
}

static int64_t wq_read(int64_t fd, void (*fn)(void *, int64_t), void *arg)
{
    return src_on(dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), (int)fd, -1, fn, arg);
}

static void src_cancel(int64_t h)
{
    osrc *s = &g_srcs[h];
    dispatch_source_cancel(s->ds);
    dispatch_semaphore_wait(s->gone, DISPATCH_TIME_FOREVER);
    dispatch_release(s->ds);
    if (s->wfd >= 0) {
        close(s->rfd);
        close(s->wfd);
    }
}

static int64_t wl_new(void)
{
    if (g_nwls >= 16)
        return -1;
    int h = g_nwls++;
    g_wls[h] = dispatch_workloop_create("bsd_b_oracle.wl");
    return h;
}

static uint64_t wl_id(int64_t h) { return (uint64_t)(uintptr_t)g_wls[h]; }

static void wl_async(int64_t h, void (*fn)(void *), void *arg) { dispatch_async_f(g_wls[h], arg, fn); }

static void nop(void *p) { (void)p; }

static void wl_wait(int64_t h) { dispatch_async_and_wait_f(g_wls[h], NULL, nop); }

static int64_t wl_user(int64_t h, void (*fn)(void *, int64_t), void *arg)
{
    int f[2];
    if (pipe(f) != 0)
        return -1;
    return src_on(g_wls[h], f[0], f[1], fn, arg);
}

static void wl_trigger(int64_t h) { write(g_srcs[h].wfd, "t", 1); }

static uint64_t wl_current(void)
{
    uint64_t v;
    memcpy(&v, (const char *)pthread_self() - 16 * 72 - 8, 8);
    return v;
}

static void wl_free(int64_t h) { dispatch_release(g_wls[h]); }

static uint64_t mem(uint64_t n)
{
    void *p = calloc(1, (size_t)n + 16);
    return (uint64_t)(uintptr_t)p;
}

static void put(uint64_t at, const void *src, uint64_t n) { memcpy((void *)(uintptr_t)at, src, (size_t)n); }

static void get(void *dst, uint64_t at, uint64_t n) { memcpy(dst, (const void *)(uintptr_t)at, (size_t)n); }

int main(void)
{
    char dir[1024];
    const char *t = getenv("TMPDIR");
    snprintf(dir, sizeof dir, "%s/bsd_b_oracle.XXXXXX", t ? t : ".");
    if (!mkdtemp(dir))
        return 2;
    bt_env e = { raw, mem, put, get, dir, 0, true, trap, spawn, join, self_port, ptr, nap, BT_NATIVE_DEADLINE, raw8, spawn, join, BT_NATIVE_THREADS, wq_run, pair, child, reap, trap8, wq_read, src_cancel, wl_new, wl_id, wl_async, wl_wait, wl_user, wl_trigger, wl_current, wl_free, false, false, false, false };
    bt_at_calls(&e);
    bt_at_flags(&e);
    bt_proc(&e);
    bt_ulock_single(&e);
    bt_psynch_single(&e);
    g_nthreads = 0;
    bt_thread_create(&e);
    bt_workq_answers(&e);
    bt_kq_calls(&e);
    bt_kq_filters(&e);
    bt_kq_machport(&e);
    bt_kwl_calls(&e);
    int rounds = getenv("BT_ROUNDS") ? atoi(getenv("BT_ROUNDS")) : 1;
    for (int i = 0; i < rounds && !e.failures; i++) {
        g_nthreads = 0;
        bt_ulock_wake(&e);
        g_nthreads = 0;
        bt_ulock_contention(&e);
        g_nthreads = 0;
        bt_psynch_cancel(&e);
        g_nthreads = 0;
        bt_psynch_mutex(&e);
        g_nthreads = 0;
        bt_psynch_cond(&e);
        g_nthreads = 0;
        bt_psynch_rwlock(&e);
        g_nthreads = 0;
        bt_kq_threads(&e);
        g_nsrcs = g_nwls = 0;
        bt_kwq_read(&e);
        bt_wl_deliver(&e);
        g_nthreads = 0;
        bt_wl_contention(&e);
    }
    rmdir(dir);
    printf("%s: %d failure(s)\n", e.failures ? "FAIL" : "ok", e.failures);
    return e.failures != 0;
}
