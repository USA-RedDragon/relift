/**
 * @file hang.c
 * @brief The hang report: who holds the guest mutexes that guest threads wait for.
 *
 * A hung game's host stacks show threads in svcArbitrateLock asleep on their condition variables, but not the thread
 * that holds the mutex: that is only in the mutex word (the holder's handle, with bit 30 set while others wait) and in
 * the kernel's waiter lists. The report reads both. For every guest thread it gives the state and what the thread
 * waits on; for every thread blocked in svcArbitrateLock it follows the word's owner handle to the holding thread, that
 * thread's state, and on along the chain while the holder itself waits for a mutex, flagging a cycle (a deadlock), a
 * handle that names no thread any more, a holder that exited and a word that is unlocked under a waiter. The threads
 * of the chains get their guest backtrace (the frame-pointer chain of the guest stack from the saved context) and,
 * on POSIX hosts, their host backtrace (taken by each thread itself in a SIGUSR2 handler).
 *
 * Triggers (POSIX hosts, after rl_hos_run_main): SIGUSR2 to the process, and a stall watch that reports once when a
 * thread has waited for one mutex longer than debug.hang_after seconds (default 60; 0 turns it off; env
 * RELIFT_HANG_AFTER) while no guest thread was woken for as long. The signal
 * handler only writes to a pipe (and calls the handler it replaced, so the heapsample library still dumps); a report
 * thread does the work. Output goes to the log, every line starting with "hang report: ".
 */
#include "crash.h"
#include "hos.h"

#include <relift/settings.h>

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#if !defined(_WIN32)
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <unistd.h>
#if defined(__linux__)
#include <sys/syscall.h>
#endif
#endif

#define HAS_LISTENERS 0x40000000u
/** @brief Longest holder chain followed. */
#define CHAIN_MAX 64
/** @brief Most threads whose stacks a report prints. */
#define INVOLVED_MAX 64
/** @brief Guest frames per backtrace. */
#define GUEST_FRAMES 24
/** @brief Host frames per backtrace. */
#define HOST_FRAMES 40

/** @brief Where a report goes. */
typedef struct rep {
    hos_hang_out *out;
    void *user;
    /** @brief Threads whose stacks the report prints. */
    hos_thread *involved[INVOLVED_MAX];
    int n_involved;
    /** @brief Findings for the closing summary. */
    int cycles, missing, exited, unlocked;
} rep;

static void line(rep *r, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

static void line(rep *r, const char *fmt, ...)
{
    char buf[640];
    int h = snprintf(buf, sizeof buf, "hang report: ");
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf + h, sizeof buf - (size_t)h, fmt, ap);
    va_end(ap);
    if (r->out)
        r->out(r->user, buf);
    else
        rl_log(RL_LOG_WARN, "switch", "%s", buf);
}

static int64_t mono_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
}

static void involve(rep *r, hos_thread *t)
{
    for (int i = 0; i < r->n_involved; i++)
        if (r->involved[i] == t)
            return;
    if (r->n_involved < INVOLVED_MAX)
        r->involved[r->n_involved++] = t;
}

/** @brief The object handle h names in the table, without a reference; NULL when none. */
static hos_kobj *handle_obj(uint32_t h)
{
    uint32_t i = h & 0x7FFF, id = (h >> 15) & 0x7FFF;
    if ((h >> 30) || i >= HOS_HANDLES || id == 0 || hos.handle_ids[i] != id)
        return NULL;
    return hos.handles[i];
}

/** @brief A handle of t in the table (the value its mutex words hold), 0 when it has none. */
static uint32_t handle_of(const hos_thread *t)
{
    for (uint32_t i = 0; i < HOS_HANDLES; i++)
        if (hos.handles[i] == &t->obj)
            return ((uint32_t)hos.handle_ids[i] << 15) | i;
    return 0;
}

static const char *kobj_name(uint32_t t)
{
    static const char *const names[] = { "?", "thread", "process", "readable event", "writable event",
                                         "session", "shared memory", "transfer memory", "resource limit" };
    return t < sizeof names / sizeof names[0] ? names[t] : "?";
}

/** @brief Appends to b at *len. */
static void cat(char *b, size_t n, size_t *len, const char *fmt, ...) __attribute__((format(printf, 4, 5)));

static void cat(char *b, size_t n, size_t *len, const char *fmt, ...)
{
    if (*len + 1 >= n)
        return;
    va_list ap;
    va_start(ap, fmt);
    int w = vsnprintf(b + *len, n - *len, fmt, ap);
    va_end(ap);
    if (w > 0)
        *len = *len + (size_t)w < n ? *len + (size_t)w : n - 1;
}

/** @brief What t does now, in words. */
static void state_text(const hos_thread *t, char *b, size_t n, int64_t now)
{
    size_t len = 0;
    b[0] = 0;
    if (t->state == HT_CREATED) {
        cat(b, n, &len, "created, not started");
        return;
    }
    if (t->state == HT_EXITED) {
        cat(b, n, &len, "exited");
        return;
    }
    switch (t->wait_kind) {
    case HW_MUTEX:
        if (t->woken) {
            cat(b, n, &len, "woken, not yet resumed after svcArbitrateLock on mutex 0x%llx",
                (unsigned long long)t->mutex_addr);
            return;
        }
        cat(b, n, &len, "blocked in svcArbitrateLock on mutex 0x%llx", (unsigned long long)t->mutex_addr);
        break;
    case HW_CONDVAR:
        cat(b, n, &len, "waiting on condition variable 0x%llx (svcWaitProcessWideKeyAtomic, mutex 0x%llx)",
            (unsigned long long)t->cv_key, (unsigned long long)t->mutex_addr);
        break;
    case HW_ARBITER: {
        uint32_t w = 0;
        bool ok = hos_read_u32(t->mutex_addr, &w);
        cat(b, n, &len, "waiting in svcWaitForAddress on 0x%llx", (unsigned long long)t->mutex_addr);
        if (ok)
            cat(b, n, &len, " (word now 0x%x)", w);
        break;
    }
    case HW_SYNC:
        cat(b, n, &len, "waiting in svcWaitSynchronization on %d object%s", t->wait_count, t->wait_count == 1 ? "" : "s");
        for (int i = 0; i < t->wait_count && i < HOS_WAIT_MAX; i++) {
            const hos_kobj *o = t->wait_objs[i];
            cat(b, n, &len, "%s%s", i ? ", " : ": ", o ? kobj_name(o->type) : "(gone)");
            if (o && o->type == KOBJ_THREAD)
                cat(b, n, &len, " %llu", (unsigned long long)((const hos_thread *)o)->id);
        }
        break;
    case HW_SLEEP:
        cat(b, n, &len, "sleeping (svcSleepThread)");
        break;
    default:
        if (t->block_ns)
            cat(b, n, &len, "blocked in the kernel");
        else if (t->cur_core >= 0)
            cat(b, n, &len, "running lifted code on core %d", t->cur_core);
        else if (hos.sched.free)
            cat(b, n, &len, "running (RELIFT_SCHED=free)");
        else if (t->runnable)
            cat(b, n, &len, "runnable, waiting for a core");
        else
            cat(b, n, &len, "in host code outside the scheduler (a service, IPC or a GPU wait)");
        break;
    }
    if (t->block_ns)
        cat(b, n, &len, ", for %.1f s%s", (double)(now - t->block_ns) / 1e9, t->woken ? " (woken, not yet resumed)" : "");
}

static void thread_line(rep *r, const hos_thread *t, int64_t now)
{
    char st[400];
    state_text(t, st, sizeof st, now);
    uint32_t h = handle_of(t);
    line(r, "thread %llu (handle 0x%x, priority %d base %d, core %d ideal %d, active core %d, cores 0x%llx): %s",
         (unsigned long long)t->id, h, t->prio, t->base_prio, t->cur_core, t->core, t->active_core,
         (unsigned long long)t->affinity, st);
}

/** @brief Follows the holder chain from a thread blocked in svcArbitrateLock. */
static void chain(rep *r, hos_thread *start, int64_t now)
{
    hos_thread *seen[CHAIN_MAX];
    int ns = 0;
    hos_thread *t = start;
    involve(r, start);
    line(r, "mutex chain from thread %llu:", (unsigned long long)start->id);
    while (ns < CHAIN_MAX) {
        seen[ns++] = t;
        uint32_t w = 0;
        if (!hos_read_u32(t->mutex_addr, &w)) {
            line(r, "  thread %llu waits for mutex 0x%llx, whose word is not mapped", (unsigned long long)t->id,
                 (unsigned long long)t->mutex_addr);
            return;
        }
        uint32_t oh = w & ~HAS_LISTENERS;
        line(r, "  thread %llu waits for mutex 0x%llx: word 0x%08x (owner handle 0x%x%s)", (unsigned long long)t->id,
             (unsigned long long)t->mutex_addr, w, oh, (w & HAS_LISTENERS) ? ", waiters bit set" : "");
        if (oh == 0) {
            line(r, "  UNLOCKED: the word holds no owner, yet thread %llu still waits (a lost wakeup)",
                 (unsigned long long)t->id);
            r->unlocked++;
            return;
        }
        hos_kobj *o = handle_obj(oh);
        hos_thread *own = o && o->type == KOBJ_THREAD ? (hos_thread *)o : NULL;
        if (t->mutex_owner && t->mutex_owner != own)
            line(r, "  note: the kernel queued thread %llu under thread %llu", (unsigned long long)t->id,
                 (unsigned long long)t->mutex_owner->id);
        if (!o) {
            line(r, "  MISSING HOLDER: handle 0x%x names no object (closed: its thread may have exited holding the "
                    "mutex)", oh);
            r->missing++;
            return;
        }
        if (!own) {
            line(r, "  MISSING HOLDER: handle 0x%x names a %s, not a thread", oh, kobj_name(o->type));
            r->missing++;
            return;
        }
        char st[400];
        state_text(own, st, sizeof st, now);
        line(r, "  held by thread %llu: %s", (unsigned long long)own->id, st);
        involve(r, own);
        if (own->state == HT_EXITED) {
            line(r, "  EXITED HOLDER: thread %llu exited holding mutex 0x%llx", (unsigned long long)own->id,
                 (unsigned long long)t->mutex_addr);
            r->exited++;
            return;
        }
        for (int i = 0; i < ns; i++)
            if (seen[i] == own) {
                char ring[300];
                size_t len = 0;
                ring[0] = 0;
                for (int k = i; k < ns; k++)
                    cat(ring, sizeof ring, &len, "%llu -> ", (unsigned long long)seen[k]->id);
                cat(ring, sizeof ring, &len, "%llu", (unsigned long long)own->id);
                line(r, "  CYCLE: threads %s wait for each other's mutexes (a deadlock)", ring);
                r->cycles++;
                return;
            }
        if (own->wait_kind != HW_MUTEX || own->woken)
            return;
        t = own;
    }
    line(r, "  chain longer than %d threads; stopped", CHAIN_MAX);
}

static void guest_frame(rep *r, int i, uint64_t a, const char *what)
{
    char place[400];
    rl_report_place(a, place, sizeof place);
    line(r, "    #%d 0x%llx%s%s", i, (unsigned long long)a, place, what);
}

/** @brief The guest backtrace of t from its saved context: pc, lr, then the frame records x29 points to. */
static void guest_stack(rep *r, const hos_thread *t)
{
    if (!t->rt || !t->rt->ctx)
        return;
    const rl_ctx *c = t->rt->ctx;
    line(r, "  guest stack of thread %llu (saved context: sp 0x%llx, fp 0x%llx%s):", (unsigned long long)t->id,
         (unsigned long long)c->sp, (unsigned long long)c->x[29],
         t->cur_core >= 0 ? "; it runs now, so this is its last save" : "");
    int n = 0;
    if (c->pc)
        guest_frame(r, n++, c->pc, " (pc)");
    uint64_t lr = c->x[30];
    if (lr)
        guest_frame(r, n++, lr, " (lr)");
    uint64_t fp = c->x[29];
    while (n < GUEST_FRAMES && fp) {
        uint64_t next = 0, ret = 0;
        if (!hos_read_u64(fp, &next) || !hos_read_u64(fp + 8, &ret) || !ret)
            break;
        if (!(n == 2 && ret == lr))
            guest_frame(r, n++, ret, "");
        if (next <= fp)
            break;
        fp = next;
    }
}

#if !defined(_WIN32)

/** @brief The thread the next host stack capture is for (its struct rl_thread), CAP_BUSY while one is written. */
static void *g_cap_target;
#define CAP_BUSY ((void *)1)
static uintptr_t g_cap_frames[HOST_FRAMES];
static int g_cap_n;
static long g_cap_tid;
static int g_cap_done;
/** @brief The write end of the report thread's wake pipe, -1 before hos_hang_install. */
static int g_wake_fd = -1;
static int g_read_fd = -1;
static int g_installed;
/** @brief The SIGUSR2 handler before hos_hang_install (the heapsample library's dump), still called for a request. */
static struct sigaction g_prev;

static long host_tid(void)
{
#if defined(__linux__)
    return (long)syscall(SYS_gettid);
#else
    return 0;
#endif
}

/** @brief A capture signal that came after its capture timed out (Linux: sent with pthread_kill), not a report request. */
static bool late_capture(const siginfo_t *si)
{
#if defined(__linux__)
    return si && si->si_code == SI_TKILL;
#else
    (void)si;
    return false;
#endif
}

/** @brief SIGUSR2: a host stack capture for this thread, else a report request for the report thread. */
static void on_sigusr2(int sig, siginfo_t *si, void *uc)
{
    int saved = errno;
    void *me = rl_thread_current();
    void *want = me;
    if (me && __atomic_compare_exchange_n(&g_cap_target, &want, CAP_BUSY, false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
        g_cap_n = rl_crash_walk_context(uc, g_cap_frames, HOST_FRAMES);
        g_cap_tid = host_tid();
        __atomic_store_n(&g_cap_done, 1, __ATOMIC_RELEASE);
    } else if (!late_capture(si)) {
        char b = 1;
        if (g_wake_fd >= 0)
            (void)!write(g_wake_fd, &b, 1);
        if (g_prev.sa_flags & SA_SIGINFO) {
            if (g_prev.sa_sigaction)
                g_prev.sa_sigaction(sig, si, uc);
        } else if (g_prev.sa_handler != SIG_DFL && g_prev.sa_handler != SIG_IGN) {
            g_prev.sa_handler(sig);
        }
    }
    errno = saved;
}

static void nap_ms(int ms)
{
    struct timespec ts = { 0, (long)ms * 1000000L };
    nanosleep(&ts, NULL);
}

/** @brief Takes t's host backtrace into fr; returns the count, -1 when it cannot ask, -2 when the thread did not answer. */
static int host_capture(const hos_thread *t, uintptr_t *fr, long *tid)
{
    if (!t->host_set || t->state != HT_RUNNING || !t->rt)
        return -1;
    if (pthread_equal(t->host, pthread_self())) {
        *tid = host_tid();
        return rl_crash_capture(fr, HOST_FRAMES);
    }
    if (!__atomic_load_n(&g_installed, __ATOMIC_ACQUIRE))
        return -1;
    __atomic_store_n(&g_cap_done, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&g_cap_target, t->rt, __ATOMIC_RELEASE);
    if (pthread_kill(t->host, SIGUSR2) != 0) {
        __atomic_store_n(&g_cap_target, NULL, __ATOMIC_RELEASE);
        return -1;
    }
    for (int i = 0; i < 500; i++) {
        if (__atomic_load_n(&g_cap_done, __ATOMIC_ACQUIRE))
            break;
        if (i == 250) {
            void *want = t->rt;
            if (__atomic_compare_exchange_n(&g_cap_target, &want, NULL, false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED))
                return -2;
        }
        nap_ms(1);
    }
    if (!__atomic_load_n(&g_cap_done, __ATOMIC_ACQUIRE))
        return -2;
    int n = g_cap_n;
    memcpy(fr, g_cap_frames, sizeof(uintptr_t) * (size_t)n);
    *tid = g_cap_tid;
    __atomic_store_n(&g_cap_target, NULL, __ATOMIC_RELEASE);
    return n;
}

static void host_stack(rep *r, const hos_thread *t)
{
    uintptr_t fr[HOST_FRAMES];
    long tid = 0;
    int n = host_capture(t, fr, &tid);
    if (n == -1)
        return;
    if (n == -2) {
        line(r, "  host stack of thread %llu: no answer to SIGUSR2 in 250 ms", (unsigned long long)t->id);
        return;
    }
    line(r, "  host stack of thread %llu (host tid %ld):", (unsigned long long)t->id, tid);
    for (int i = 0; i < n; i++) {
        char sym[300] = "?";
        rl_fn_hit h;
        if (rl_fn_find_host(fr[i], &h) && h.fn)
            snprintf(sym, sizeof sym, "lifted %s (guest 0x%llx)",
                     h.fn->guest_name ? h.fn->guest_name : h.fn->host_sym ? h.fn->host_sym : "?",
                     (unsigned long long)h.fn->fn_addr);
        else if (!rl_crash_os_symbolize(fr[i], sym, sizeof sym))
            strcpy(sym, "?");
        line(r, "    #%d 0x%llx %s", i, (unsigned long long)fr[i], sym);
    }
}

#else

static void host_stack(rep *r, const hos_thread *t)
{
    (void)r;
    (void)t;
}

#endif

/** @brief Takes the kernel lock, waiting up to 1 s; false when another thread kept it. */
static bool lock_for_report(void)
{
    for (int i = 0; i < 1000; i++) {
        if (pthread_mutex_trylock(&hos.lock) == 0)
            return true;
        struct timespec ts = { 0, 1000000L };
        nanosleep(&ts, NULL);
    }
    return false;
}

void hos_hang_report(const char *reason, bool host_stacks, hos_hang_out *out, void *user)
{
    rep r;
    memset(&r, 0, sizeof r);
    r.out = out;
    r.user = user;
    hos_thread *self = hos_current();
    bool locked = lock_for_report();
    int64_t now = mono_ns();
    int n = 0, mutex_waits = 0;
    for (hos_thread *t = hos.threads; t; t = t->next_all) {
        n++;
        if (t->state == HT_RUNNING && t->wait_kind == HW_MUTEX && !t->woken)
            mutex_waits++;
    }
    line(&r, "begin (%s): %d guest threads, %d blocked in svcArbitrateLock%s", reason ? reason : "asked", n, mutex_waits,
         locked ? "" : "; the kernel lock stayed held for 1 s, so this is read without it");
    for (int32_t c = 0; c < hos_cores(); c++) {
        const hos_core *k = &hos.sched.cores[c];
        char held[48] = "idle", chosen[48] = "no thread";
        if (k->holder)
            snprintf(held, sizeof held, "held by thread %llu", (unsigned long long)k->holder->id);
        if (k->selected)
            snprintf(chosen, sizeof chosen, "thread %llu", (unsigned long long)k->selected->id);
        line(&r, "core %d: %s, chosen %s%s%s", c, held, chosen,
             k->pinned ? "; the holder is pinned (it disabled preemption)" : "",
             k->preempt_ns ? "; the holder was asked to give the core up" : "");
    }
    for (hos_thread *t = hos.threads; t; t = t->next_all) {
        thread_line(&r, t, now);
        if (t->state == HT_RUNNING && t->rt && t->rt->ctx) {
            char pc[300], lr[300];
            rl_report_place(t->rt->ctx->pc, pc, sizeof pc);
            rl_report_place(t->rt->ctx->x[30], lr, sizeof lr);
            line(&r, "  pc 0x%llx%s, lr 0x%llx%s", (unsigned long long)t->rt->ctx->pc, pc,
                 (unsigned long long)t->rt->ctx->x[30], lr);
        }
    }
    for (hos_thread *t = hos.threads; t; t = t->next_all)
        if (t->state == HT_RUNNING && t->wait_kind == HW_MUTEX && !t->woken)
            chain(&r, t, now);
    /* A woken mutex owner cannot resume until the selected core's holder
     * yields. Include that holder even if it is not waiting on a mutex. */
    for (int32_t c = 0; c < hos_cores(); c++) {
        const hos_core *k = &hos.sched.cores[c];
        if (k->selected && k->selected->woken && k->selected->wait_kind == HW_MUTEX && k->holder)
            involve(&r, k->holder);
    }
    for (int i = 0; i < r.n_involved; i++) {
        guest_stack(&r, r.involved[i]);
        if (host_stacks && r.involved[i] != self)
            host_stack(&r, r.involved[i]);
    }
    line(&r, "end: %d cycle%s, %d missing holder%s, %d exited holder%s, %d unlocked word%s under a waiter", r.cycles,
         r.cycles == 1 ? "" : "s", r.missing, r.missing == 1 ? "" : "s", r.exited, r.exited == 1 ? "" : "s", r.unlocked,
         r.unlocked == 1 ? "" : "s");
    if (locked)
        hos_unlock();
}

#if !defined(_WIN32)

/** @brief The thread waiting longest in svcArbitrateLock, longer than limit_ns; NULL when none. */
static const hos_thread *stalled(int64_t limit_ns, int64_t *waited)
{
    const hos_thread *worst = NULL;
    int64_t now = mono_ns();
    if (pthread_mutex_trylock(&hos.lock) != 0)
        return NULL;
    for (hos_thread *t = hos.threads; t; t = t->next_all)
        if (t->state == HT_RUNNING && t->wait_kind == HW_MUTEX && !t->woken && t->block_ns &&
            now - t->block_ns > limit_ns && (!worst || t->block_ns < worst->block_ns))
            worst = t;
    if (worst)
        *waited = now - worst->block_ns;
    hos_unlock();
    return worst;
}

static void *report_main(void *arg)
{
    (void)arg;
    bool reported = false;
    uint64_t last_wakes = hos_wakes();
    int64_t quiet_since = mono_ns();
    for (;;) {
        struct pollfd p = { g_read_fd, POLLIN, 0 };
        int rc = poll(&p, 1, 1000);
        if (rc > 0 && (p.revents & POLLIN)) {
            char b[64];
            (void)!read(g_read_fd, b, sizeof b);
            hos_hang_report("SIGUSR2", true, NULL, NULL);
            continue;
        }
        /* A thread parked on a mutex while others go on is the game's own business, not a hang: report by itself only
         * when no guest thread was woken over the whole limit as well (nothing made progress). */
        uint64_t wakes = hos_wakes();
        int64_t now = mono_ns();
        if (wakes != last_wakes) {
            last_wakes = wakes;
            quiet_since = now;
        }
        int64_t after = rl_setting_int("debug.hang_after") * 1000000000ll;
        if (after <= 0)
            continue;
        int64_t waited = 0;
        const hos_thread *t = stalled(after, &waited);
        if (!t) {
            reported = false;
        } else if (!reported && now - quiet_since > after) {
            char why[128];
            snprintf(why, sizeof why, "a thread has waited for a mutex for %lld s and no guest thread woke for %lld s",
                     (long long)(waited / 1000000000ll), (long long)((now - quiet_since) / 1000000000ll));
            hos_hang_report(why, true, NULL, NULL);
            reported = true;
        }
    }
    return NULL;
}

void hos_hang_install(void)
{
    if (__atomic_exchange_n(&g_installed, 1, __ATOMIC_ACQ_REL))
        return;
    int fds[2];
    if (pipe(fds) != 0) {
        __atomic_store_n(&g_installed, 0, __ATOMIC_RELEASE);
        return;
    }
    fcntl(fds[0], F_SETFL, fcntl(fds[0], F_GETFL) | O_NONBLOCK);
    fcntl(fds[1], F_SETFL, fcntl(fds[1], F_GETFL) | O_NONBLOCK);
    g_read_fd = fds[0];
    g_wake_fd = fds[1];
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = on_sigusr2;
    sa.sa_flags = SA_SIGINFO | SA_RESTART;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGUSR2, &sa, &g_prev);
    pthread_t th;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    if (pthread_create(&th, &attr, report_main, NULL) == 0) {
#if defined(__linux__)
        pthread_setname_np(th, "relift-hang");
#endif
    }
    pthread_attr_destroy(&attr);
}

#else

void hos_hang_install(void) {}

#endif
