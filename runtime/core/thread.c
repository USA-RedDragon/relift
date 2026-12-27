/**
 * @file thread.c
 * @brief Host threads backing guest threads, each with the CPU layer's
 * context, the pending records and fatal guest reports.
 */
#if defined(_WIN32)
#define _CRT_RAND_S
#endif
#include "core.h"
#include "place.h"
#include "gdbstub.h"
#include <relift/finish.h>
#include "../host/code_threads.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#if defined(_WIN32)
#include <malloc.h>
#include <windows.h>
#elif defined(RL_CARTRIDGE)
#include <malloc.h>
#else
#include <pthread.h>
#include <relift/thread_name.h>
#include <sched.h>
#include <unistd.h>
#endif

#if defined(RL_CARTRIDGE)
static struct rl_thread *t_self;
#else
static _Thread_local struct rl_thread *t_self;
#endif
static uint8_t *g_mem;

/** @brief Host stack size of a guest thread: lifted frames live there. */
#define HOST_STACK (16u << 20)

struct rl_thread *rl_thread_current(void) { return t_self; }

uint8_t *rl_mem_base(void) { return g_mem; }
void rl_set_mem_base(uint8_t *base) { g_mem = base; }

void rl_thread_bind(struct rl_thread *t)
{
    const rl_cpu_desc *cpu = t && t->ctx ? rl_ctx_cpu(t->ctx) : NULL;
    rl_code_bind(t != NULL);
    t_self = t;
#if !defined(RL_CARTRIDGE)
    rl_fault_thread_init();
    if (t)
        rl_place_guest_thread(); /* once per host thread: off the render thread's core */
#endif
    if (t && t->ctx && cpu && cpu->bind)
        cpu->bind(t->ctx);
}

int rl_thread_priority_scale(uint32_t rank, uint32_t normal_rank, uint32_t max_rank, int low, int normal, int high)
{
    if (rank > max_rank || normal_rank > max_rank || low > normal || normal > high || rank == normal_rank)
        return normal;
    if (rank < normal_rank)
        return (int)((int64_t)normal - (int64_t)((uint64_t)(normal_rank - rank) * (uint64_t)((int64_t)normal - low) / normal_rank));
    return (int)((int64_t)normal + (int64_t)((uint64_t)(rank - normal_rank) * (uint64_t)((int64_t)high - normal) / (max_rank - normal_rank)));
}

bool rl_thread_priority_hint(struct rl_thread *t, uint32_t rank, uint32_t normal_rank, uint32_t max_rank)
{
    if (!t || !max_rank || normal_rank > max_rank || rank > max_rank)
        return false;
#if defined(RL_CARTRIDGE) || defined(__wasi__)
    return false;
#elif defined(_WIN32)
    HANDLE target = t == t_self ? GetCurrentThread() : (HANDLE)t->host;
    int priority = rl_thread_priority_scale(rank, normal_rank, max_rank, THREAD_PRIORITY_LOWEST, THREAD_PRIORITY_NORMAL, THREAD_PRIORITY_HIGHEST);
    return target && SetThreadPriority(target, priority) != 0;
#else
    if (t != t_self && !t->host)
        return false;
    pthread_t target = t == t_self ? pthread_self() : *(pthread_t *)t->host;
    struct sched_param param;
    int policy;
    if (pthread_getschedparam(target, &policy, &param) != 0)
        return false;
    int low = sched_get_priority_min(policy), high = sched_get_priority_max(policy);
    if (low < 0 || high <= low)
        return false;
    int normal = low;
    pthread_attr_t attrs;
    if (pthread_attr_init(&attrs) == 0) {
        int default_policy;
        struct sched_param defaults;
        if (pthread_attr_getschedpolicy(&attrs, &default_policy) == 0 && default_policy == policy &&
            pthread_attr_getschedparam(&attrs, &defaults) == 0 && defaults.sched_priority >= low && defaults.sched_priority <= high)
            normal = defaults.sched_priority;
        pthread_attr_destroy(&attrs);
    }
    param.sched_priority = rl_thread_priority_scale(rank, normal_rank, max_rank, low, normal, high);
    return pthread_setschedparam(target, policy, &param) == 0;
#endif
}

struct rl_thread *rl_thread_alloc(void) { return rl_thread_alloc_cpu(0); }

struct rl_thread *rl_thread_alloc_cpu(uint32_t id)
{
    const rl_cpu_desc *cpu = rl_core_cpu_at(id);
    if (!cpu)
        return NULL;
    struct rl_thread *t = calloc(1, sizeof *t);
    if (!t)
        return NULL;
    void *p = NULL;
#if defined(_WIN32)
    p = _aligned_malloc(cpu->ctx_size, cpu->ctx_align);
    if (!p) {
#elif defined(RL_CARTRIDGE)
    p = memalign(cpu->ctx_align, cpu->ctx_size);
    if (!p) {
#else
    if (posix_memalign(&p, cpu->ctx_align, cpu->ctx_size) != 0) {
#endif
        free(t);
        return NULL;
    }
    memset(p, 0, cpu->ctx_size);
    if (rl_core_own_ctx(p, id) != 0) {
#if defined(_WIN32)
        _aligned_free(p);
#else
        free(p);
#endif
        free(t);
        return NULL;
    }
    t->ctx = p;
    rl_ctx_common *k = rl_common(t->ctx);
    k->thread = t;
    k->pend.sp = RL_SP_NONE;
    if (id)
        rl_dispatch_own(t->ctx, NULL, 0, 0);
    else
        rl_dispatch_view(t->ctx);
    if (cpu->ctx_init)
        cpu->ctx_init(t->ctx);
    return t;
}

void rl_thread_free(struct rl_thread *t)
{
    if (!t)
        return;
    if (t->release_context)
        t->release_context(t->ctx);
    if (t->ctx)
        rl_core_disown_ctx(t->ctx);
#if defined(_WIN32)
    _aligned_free(t->ctx);
#else
    free(t->ctx);
#endif
    free(t->host);
    free(t);
}

#if !defined(RL_CARTRIDGE)
typedef struct spawn_arg {
    struct rl_thread *t;
    rl_thread_body *body;
} spawn_arg;

#if defined(_WIN32)
static DWORD WINAPI spawn_main(void *p)
{
    spawn_arg a = *(spawn_arg *)p;
    free(p);
    rl_thread_bind(a.t);
    a.body(a.t);
    return 0;
}

int rl_thread_spawn(struct rl_thread *t, rl_thread_body *body)
{
    spawn_arg *a = malloc(sizeof *a);
    if (!a)
        return -1;
    a->t = t;
    a->body = body;
    HANDLE h = CreateThread(NULL, HOST_STACK, spawn_main, a, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
    if (!h) {
        free(a);
        return -1;
    }
    t->host = h;
    return 0;
}

void rl_thread_join(struct rl_thread *t)
{
    if (t && t->host) {
        WaitForSingleObject((HANDLE)t->host, INFINITE);
        CloseHandle((HANDLE)t->host);
        t->host = NULL;
    }
}

void rl_thread_detach(struct rl_thread *t)
{
    if (t && t->host) {
        CloseHandle((HANDLE)t->host);
        t->host = NULL;
    }
}

void rl_sleep_ns(uint64_t ns)
{
    static _Thread_local HANDLE timer;
    if (!timer)
        timer = CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    if (timer) {
        LARGE_INTEGER due;
        due.QuadPart = -(LONGLONG)((ns + 99) / 100);
        if (SetWaitableTimer(timer, &due, 0, NULL, NULL, FALSE)) {
            WaitForSingleObject(timer, INFINITE);
            return;
        }
    }
    Sleep((DWORD)((ns + 999999) / 1000000));
}

void rl_host_yield(void) { SwitchToThread(); }

bool rl_host_random(void *dst, size_t n)
{
    uint8_t *p = dst;
    while (n) {
        unsigned int v;
        if (rand_s(&v) != 0)
            return false;
        size_t k = n < sizeof v ? n : sizeof v;
        memcpy(p, &v, k);
        p += k;
        n -= k;
    }
    return true;
}

#else
static void *spawn_main(void *p)
{
    rl_code_created();
    static unsigned next_id;
    rl_thread_number("rl-guest", __atomic_add_fetch(&next_id, 1, __ATOMIC_RELAXED));
    spawn_arg a = *(spawn_arg *)p;
    free(p);
    rl_thread_bind(a.t);
    a.body(a.t);
    rl_place_role_leave();
    rl_code_bind(0);
    return NULL;
}

int rl_thread_spawn(struct rl_thread *t, rl_thread_body *body)
{
    pthread_attr_t attr;
    spawn_arg *a = malloc(sizeof *a);
    pthread_t *h = malloc(sizeof *h);
    if (!a || !h) {
        free(a);
        free(h);
        return -1;
    }
    a->t = t;
    a->body = body;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, HOST_STACK);
    rl_code_create_begin();
    int rc = pthread_create(h, &attr, spawn_main, a);
    rl_code_create_end(rc != 0);
    pthread_attr_destroy(&attr);
    if (rc != 0) {
        free(a);
        free(h);
        return -1;
    }
    free(t->host);
    t->host = h;
    return 0;
}

void rl_thread_join(struct rl_thread *t)
{
    if (t && t->host) {
        int active = rl_code_wait_begin();
        pthread_join(*(pthread_t *)t->host, NULL);
        rl_code_wait_end(active);
        free(t->host);
        t->host = NULL;
    }
}

void rl_thread_detach(struct rl_thread *t)
{
    if (t && t->host) {
        pthread_t *h = t->host;
        t->host = NULL;
        pthread_detach(*h);
        free(h);
    }
}

void rl_sleep_ns(uint64_t ns)
{
    struct timespec ts = { (time_t)(ns / 1000000000ull), (long)(ns % 1000000000ull) };
    int active = rl_code_wait_begin();
    int rc;
    do {
        rc = nanosleep(&ts, &ts);
    } while (rc != 0 && errno == EINTR);
    int error = rc ? errno : 0;
    rl_code_wait_end(active);
    if (rc != 0)
        rl_stop("sleep", "nanosleep failed: %s", strerror(error));
}

void rl_host_yield(void) { sched_yield(); }

bool rl_host_random(void *dst, size_t n)
{
    FILE *f = fopen("/dev/urandom", "rb");
    if (!f)
        return false;
    bool ok = !n || fread(dst, n, 1, f) == 1;
    fclose(f);
    return ok;
}

#endif
#endif

int rl_pend_exit_process(rl_ctx *c, uint32_t code)
{
    rl_pending *p = &rl_common(c)->pend;
    p->kind = RL_PEND_EXIT_PROCESS;
    p->code = code;
    p->sp = RL_SP_NONE;
    p->pc = 0;
    return RL_PENDING;
}

int rl_pend_exit_thread(rl_ctx *c)
{
    rl_pending *p = &rl_common(c)->pend;
    p->kind = RL_PEND_EXIT_THREAD;
    p->code = 0;
    p->sp = RL_SP_NONE;
    p->pc = 0;
    return RL_PENDING;
}

uint32_t rl_stop_code_miss(rl_ctx *c, const char *kind, const rl_miss_info *m, const char *fmt, ...)
{
    char what[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(what, sizeof what, fmt, ap);
    va_end(ap);
    rl_report_stop(c, kind, what, m, NULL, 0);
    return RL_EXIT_SOFTWARE;
}

uint32_t rl_stop_code(rl_ctx *c, const char *kind, const char *fmt, ...)
{
    char what[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(what, sizeof what, fmt, ap);
    va_end(ap);
    return rl_stop_code_miss(c, kind, NULL, "%s", what);
}

int rl_guest_fatal(rl_ctx *c, const char *tag, const char *fmt, ...)
{
    char what[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(what, sizeof what, fmt, ap);
    va_end(ap);
    rl_report_stop(c, tag, what, NULL, NULL, 0);
    return rl_pend_exit_process(c, RL_EXIT_SOFTWARE);
}

int rl_guest_stop_at(rl_ctx *c, const char *kind, uint64_t pc, const char *fmt, ...)
{
    char what[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(what, sizeof what, fmt, ap);
    va_end(ap);
    rl_miss_info m = { pc, pc, RL_MISS_NONE, 0 };
    rl_report_stop(c, kind, what, &m, NULL, 0);
    return rl_pend_exit_process(c, RL_EXIT_SOFTWARE);
}