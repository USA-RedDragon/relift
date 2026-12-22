/** @file finish.c
 * @brief Process boundary. Also built without the window backend.
 *
 * Output claims are exactly once. Normally they complete serially before
 * flush. On forced shutdown, remaining claims get independent workers and a
 * bounded drain. The hard deadline wins over a stuck sink (including one
 * already running); neither completion nor thread creation can be guaranteed
 * in a wedged process. No guest callback runs on the watchdog.
 */
#if !defined(_WIN32) && !defined(__wasi__) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif
#include "core.h"
#include "quit.h"
#include <relift/finish.h>

#include <stdatomic.h>
#include <errno.h>
#if defined(_WIN32)
#include <windows.h>
#else
#include <time.h>
#include <unistd.h>
#endif

/* Transition table. The locked step only selects work; all callbacks,
 * clocks, waits, thread creation and stdio run outside the lock.
 *
 * From                  Event                            To / action
 * idle, done-and-reset  first registration or request     running; apply event
 * running               process exit                     cleanup-owned (provisional)
 * cleanup-owned         next guest / hook                 consume one, call unlocked
 * cleanup-owned         hook returns                      running, or finalize queued boundary
 * cleanup-owned         guests exhausted, no hook         finalizing (request status)
 * running, cleanup owner main / terminal                  finalizing (explicit status)
 * cleanup, finalizing   other request / other boundary    ignore / queue with own deadline
 * finalizing            next sink                         consume one, then flush unlocked
 * finalizing            recursive terminal                hard-stop (committed status)
 * finalizing            flush complete, sole plain main   CRT-shutdown or done-and-reset
 * finalizing            other flush complete              hard-stop
 * CRT-shutdown          atexit main / terminal            hard-stop (committed status)
 * any live state        first signal                      arm once; dispatch only if running
 * any live state        watchdog / waiter timeout          hard-stop; claim remaining sinks
 * hard-stop             concurrent terminal               join bounded drain, never redispatch
 *
 * Dispatch is orthogonal to ownership: a listener can request cleanup on
 * this or another thread. Signal delivery (sigwait / console thread) is not
 * itself terminal. A queued caller cannot overtake an earlier guest request.
 * A main nested inside cleanup must not return into that guest stack.
 */
enum phase { IDLE, RUNNING, CLEANUP_OWNED, CRT_SHUTDOWN, FINALIZING, HARD_STOP, DONE_RESET };
enum event {
    REQUEST, MAIN, TERMINAL, SIGNAL, WINDOW_CLOSE, WINDOW_EVENT, RELEASE, WATCHDOG, TIMEOUT, CHECK_OWNER,
    NEXT_GUEST, INTERCEPTED, NEXT_SINK, SINK_DONE, FLUSHED,
    SET_GRACE, SET_HOOK, ADD_GUEST, ADD_SINK, SET_LISTENER, DRAIN_STATUS
};
typedef void (*callback)(void);
struct machine {
    enum phase phase;
    uintptr_t owner, waiter, dispatcher;
    struct rl_quit_event *events;
    unsigned queued;
    bool mobile, watched, listener_active, returning, pending_main, skip_drain;
    uint32_t request, status, pending, signal_code, grace_ms;
    bool grace_set;
    rl_exit_hook *hook;
    rl_window_event_fn *listener;
    void *user;
    callback guest[8], sinks[8];
    unsigned nguest, cursor, nsinks, remaining, active;
};
struct input {
    enum event event;
    struct rl_quit_event *delivery;
    bool expired;
    uintptr_t who;
    uint32_t code;
    callback fn;
    rl_exit_hook *hook;
    rl_window_event_fn *listener;
    void *user;
};
struct action {
    enum { NOTHING, CONTINUE_GUEST, CALL_GUEST, CALL_HOOK, CONTINUE_SINK, CALL_SINK,
           FLUSH, RETURN_MAIN, WAIT, WAIT_LISTENER, STOP } kind;
    enum event retry;
    uint32_t code, wait_ms;
    bool ok, arm, dispatch, skip_drain;
    callback fn, batch[8];
    unsigned count;
    rl_exit_hook *hook;
    rl_window_event_fn *listener;
    void *user;
};

static struct action transition(struct machine *m, struct input in)
{
    struct action a = { 0 };
    bool open = m->phase == IDLE || m->phase == DONE_RESET || m->phase == RUNNING;
    bool committed = m->phase == FINALIZING || m->phase == CRT_SHUTDOWN || m->phase == HARD_STOP;
    bool other_listener = m->listener_active && m->dispatcher != in.who;
    for (const struct rl_quit_event *e = m->events; e && !other_listener; e = e->next)
        other_listener = e->owner != in.who;
    if (open && in.event != DRAIN_STATUS)
        m->phase = RUNNING;
    switch (in.event) {
    case SET_LISTENER:
        if (!committed) {
            m->listener = in.listener;
            m->user = in.listener ? in.user : NULL;
        }
        break;
    case SET_HOOK:
        if (!committed)
            m->hook = in.hook;
        break;
    case ADD_GUEST:
    case ADD_SINK:
        if ((in.event == ADD_GUEST ? open : !committed) && in.fn) {
            callback *list = in.event == ADD_GUEST ? m->guest : m->sinks;
            unsigned *count = in.event == ADD_GUEST ? &m->nguest : &m->nsinks;
            unsigned i = 0;
            while (i < *count && list[i] != in.fn)
                ++i;
            if (i < 8) {
                if (i == *count)
                    list[(*count)++] = in.fn;
                a.ok = true;
            }
        }
        break;
    case SET_GRACE:
        if (!m->watched) {
            /* Windows treats UINT32_MAX as infinite. */
            m->grace_set = in.code != UINT32_MAX;
            m->grace_ms = in.code;
        }
        break;
    case SIGNAL:
        a.wait_ms = m->grace_set ? m->grace_ms : 3000;
        if (m->phase == HARD_STOP)
            break;
        a.arm = !m->watched;
        if (a.arm)
            m->signal_code = in.code;
        m->watched = true;
        __attribute__((fallthrough));
    case WINDOW_CLOSE:
        if (open && !m->dispatcher) {
            m->dispatcher = in.who;
            a.dispatch = true;
            a.listener = m->listener;
            a.user = m->user;
            m->listener_active = a.listener != NULL;
        }
        break;
    case WINDOW_EVENT:
        if (open && !m->watched && m->listener) {
            in.delivery->owner = in.who;
            in.delivery->next = m->events;
            m->events = in.delivery;
            a.dispatch = true;
            a.listener = m->listener;
            a.user = m->user;
        }
        break;
    case RELEASE:
        if (in.delivery) {
            struct rl_quit_event **slot = &m->events;
            while (*slot && *slot != in.delivery)
                slot = &(*slot)->next;
            if (*slot)
                *slot = in.delivery->next;
        } else if (m->dispatcher == in.who) {
            m->dispatcher = 0;
            m->listener_active = false;
        }
        break;
    case REQUEST:
        if (open) {
            m->phase = CLEANUP_OWNED;
            m->owner = in.who;
            m->request = in.code;
            a.kind = CONTINUE_GUEST;
        }
        break;
    case NEXT_GUEST:
        if (m->phase != CLEANUP_OWNED)
            goto stop;
        if (m->cursor < m->nguest) {
            a.kind = CALL_GUEST;
            a.fn = m->guest[m->cursor++];
        } else if (m->hook) {
            a.kind = CALL_HOOK;
            a.hook = m->hook;
            a.code = m->request;
        } else {
            m->status = m->request;
            goto finalize;
        }
        break;
    case INTERCEPTED:
        if (m->phase != CLEANUP_OWNED)
            goto stop;
        if (m->queued) {
            /* An intercepted request returns on its own thread. Only the
             * waiting main may return to the host on the main stack. */
            m->owner = m->waiter;
            m->returning = m->pending_main;
            --m->queued;
            m->status = m->pending;
            goto finalize;
        }
        m->owner = 0;
        m->phase = RUNNING;
        break;
    case MAIN:
    case TERMINAL:
        if (m->phase == CRT_SHUTDOWN || m->phase == HARD_STOP)
            goto stop;
        if (!open && m->owner != in.who) {
            if (!m->queued++) {
                m->pending = in.code;
                m->pending_main = in.event == MAIN;
                m->waiter = in.who;
            }
            a.kind = WAIT;
            a.wait_ms = 500;
            break;
        }
        if (committed)
            goto stop;
        m->owner = in.who;
        m->status = in.code;
        m->returning = open && in.event == MAIN;
    finalize:
        m->phase = FINALIZING;
        m->remaining = m->nsinks;
        if (m->owner == in.who)
            a.kind = CONTINUE_SINK;
        break;
    case CHECK_OWNER:
        a.kind = m->phase == FINALIZING && m->owner == in.who ? CONTINUE_SINK : WAIT;
        break;
    case NEXT_SINK:
        if (m->phase != FINALIZING)
            goto stop;
        if (other_listener) {
            if (m->watched || !in.expired)
                goto wait_listener;
            goto stop;
        }
        if (m->remaining) {
            ++m->active;
            a.kind = CALL_SINK;
            a.fn = m->sinks[--m->remaining];
        } else {
            a.kind = FLUSH;
        }
        break;
    case SINK_DONE:
        --m->active;
        break;
    case DRAIN_STATUS:
        a.ok = !m->active;
        break;
    case FLUSHED:
        if (m->phase != FINALIZING || !m->returning || m->watched || m->queued)
            goto stop;
        a.kind = RETURN_MAIN;
        a.code = m->status;
        if (m->mobile) {
            /* Keep only process-lifetime sinks, e.g. the Android log pump. */
            struct machine clean = { .phase = DONE_RESET, .mobile = true, .nsinks = m->nsinks, .events = m->events };
            for (unsigned i = 0; i < m->nsinks; ++i)
                clean.sinks[i] = m->sinks[i];
            *m = clean;
        } else {
            m->phase = CRT_SHUTDOWN;
            m->owner = 0;
        }
        break;
    case TIMEOUT:
        if (m->watched && other_listener && m->phase != HARD_STOP)
            goto wait_listener;
        __attribute__((fallthrough));
    case WATCHDOG:
        if (!committed)
            m->status = in.event == TIMEOUT ? m->pending : m->watched ? m->signal_code : in.code;
    stop:
        if (m->phase != HARD_STOP && in.event != WATCHDOG && in.event != TIMEOUT &&
            other_listener && (m->watched || !in.expired))
            goto wait_listener;
        if (m->listener_active || m->events)
            m->skip_drain = true;
        if (!committed)
            m->remaining = m->nsinks;
        m->phase = HARD_STOP;
        a.kind = STOP;
        a.code = m->status;
        a.skip_drain = m->skip_drain;
        if (a.skip_drain)
            m->remaining = 0;
        while (m->remaining)
            a.batch[a.count++] = m->sinks[--m->remaining];
        m->active += a.count;
        break;
    }
    return a;

wait_listener:
    a.kind = WAIT_LISTENER;
    a.retry = in.event;
    a.code = in.code;
    a.wait_ms = m->watched ? 0 : 500;
    return a;
}

static struct machine process = {
#if defined(__ANDROID__) || defined(__wasi__)
    .mobile = true,
#else
    .mobile = false,
#endif
};
static atomic_flag lock = ATOMIC_FLAG_INIT;
static _Thread_local char identity;

static struct action step(struct input in)
{
    in.who = (uintptr_t)&identity;
    while (atomic_flag_test_and_set_explicit(&lock, memory_order_acquire))
        ;
    struct action a = transition(&process, in);
    atomic_flag_clear_explicit(&lock, memory_order_release);
    return a;
}

static struct action send_event(enum event e) { return step((struct input){ .event = e }); }
void rl_set_exit_hook(rl_exit_hook *hook) { step((struct input){ .event = SET_HOOK, .hook = hook }); }
bool rl_at_process_exit(callback fn) { return step((struct input){ .event = ADD_GUEST, .fn = fn }).ok; }
bool rl_at_runtime_finish(callback fn) { return step((struct input){ .event = ADD_SINK, .fn = fn }).ok; }

#if defined(RL_PROFILE_GENERATE)
#include <stdlib.h>
#include <string.h>

int __llvm_profile_dump(void);
void __llvm_profile_set_filename(const char *name);

static void profile_dump(void) { (void)__llvm_profile_dump(); }

__attribute__((constructor)) static void profile_start(void)
{
    static char name[4096 + 32];
    char dir[4096];
    const char *env = getenv("LLVM_PROFILE_FILE");
    if ((!env || !*env) && rl_exe_dir(dir, sizeof dir)) {
        size_t n = strlen(dir);
        snprintf(name, sizeof name, "%s%sprofile/raw/%%p.profraw", dir,
                 n && dir[n - 1] == '/' ? "" : "/");
        __llvm_profile_set_filename(name);
    }
    /* The process sink runs before _exit and dump marks the LLVM atexit
     * hook finished, so return from main does not count the same run twice. */
    if (!rl_at_runtime_finish(profile_dump))
        rl_log(RL_LOG_WARN, "profile", "cannot register LLVM profile output");
}
#endif

void rl_window_set_events(rl_window_event_fn *fn, void *user)
{
    step((struct input){ .event = SET_LISTENER, .listener = fn, .user = user });
}

void rl_window_set_quit_grace(uint32_t ms) { step((struct input){ .event = SET_GRACE, .code = ms }); }

static struct rl_quit_dispatch begin_dispatch(enum event e, uint32_t code, struct rl_quit_event *delivery)
{
    struct action a = step((struct input){ .event = e, .code = code, .delivery = delivery });
    return (struct rl_quit_dispatch){ a.arm, a.dispatch, a.wait_ms, a.listener, a.user };
}

struct rl_quit_dispatch rl_quit_begin(uint32_t code) { return begin_dispatch(SIGNAL, code, NULL); }
struct rl_quit_dispatch rl_quit_begin_close(void) { return begin_dispatch(WINDOW_CLOSE, 0, NULL); }
struct rl_quit_dispatch rl_quit_begin_event(struct rl_quit_event *delivery)
{
    return begin_dispatch(WINDOW_EVENT, 0, delivery);
}
void rl_quit_end_event(struct rl_quit_event *delivery)
{
    step((struct input){ .event = RELEASE, .delivery = delivery });
}
void rl_quit_end(void) { send_event(RELEASE); }

static uint64_t now_ms(void)
{
#if defined(_WIN32)
    return GetTickCount64();
#elif defined(__wasi__)
    return 0; /* no competing host threads */
#else
    struct timespec t;
    if (clock_gettime(CLOCK_MONOTONIC, &t))
        return 0;
    return (uint64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
#endif
}

static void yield_wait(void)
{
#if defined(_WIN32)
    Sleep(1);
#elif !defined(__wasi__)
    nanosleep(&(struct timespec){ .tv_nsec = 1000000 }, NULL);
#endif
}

static bool before_deadline(uint64_t start, unsigned ms)
{
    if (!start || now_ms() - start >= ms)
        return false;
    yield_wait();
    return true;
}

#if !defined(__wasi__)
static void *emergency_sink(void *arg)
{
    callback fn = *(callback *)arg;
    fn();
    send_event(SINK_DONE);
    return NULL;
}
#endif

static void drain(struct action a)
{
#if !defined(__wasi__)
    static callback args[sizeof a.batch / sizeof a.batch[0]];
    uint64_t start = now_ms();
    for (unsigned i = 0; i < a.count; ++i) {
        pthread_t worker;
        args[i] = a.batch[i];
        if (pthread_create(&worker, NULL, emergency_sink, &args[i]))
            send_event(SINK_DONE);
    }
    while (!send_event(DRAIN_STATUS).ok && before_deadline(start, 100))
        ;
#else
    for (unsigned i = 0; i < a.count; ++i)
        a.batch[i]();
#endif
}

static _Noreturn void hard_stop(struct action a)
{
    if (!a.skip_drain)
        drain(a);
#if defined(_WIN32)
    TerminateProcess(GetCurrentProcess(), a.code);
    __builtin_unreachable();
#else
    _exit((int)a.code);
#endif
}

_Noreturn void rl_quit_stop(uint32_t code)
{
    hard_stop(step((struct input){ .event = WATCHDOG, .code = code }));
}

static int finish(enum event e, uint32_t code)
{
    struct action a = step((struct input){ .event = e, .code = code });
    uint64_t listener_start = 0;
    bool waiting_listener = false;
    for (;;) {
        if (a.kind != WAIT_LISTENER)
            waiting_listener = false;
        switch (a.kind) {
        case NOTHING:
            return 0;
        case CALL_GUEST:
            a.fn();
            /* fall through */
        case CONTINUE_GUEST:
            a = send_event(NEXT_GUEST);
            break;
        case CALL_HOOK:
            a.hook(a.code);
            a = send_event(INTERCEPTED);
            break;
        case CALL_SINK:
            a.fn();
            send_event(SINK_DONE);
            /* fall through */
        case CONTINUE_SINK:
            a = send_event(NEXT_SINK);
            break;
        case FLUSH:
            fflush(stdout);
            fflush(stderr);
            a = send_event(FLUSHED);
            break;
        case RETURN_MAIN:
            return (int)a.code;
        case WAIT: {
            /* Not tied to the signal watchdog. Even a caller holding a
             * stream lock needed by the owner will reach this deadline. */
            uint64_t start = now_ms();
            unsigned budget = a.wait_ms;
            while (before_deadline(start, budget)) {
                a = send_event(CHECK_OWNER);
                if (a.kind != WAIT)
                    break;
            }
            if (a.kind == WAIT)
                a = send_event(TIMEOUT);
            break;
        }
        case WAIT_LISTENER: {
            if (!waiting_listener) {
                listener_start = now_ms();
                waiting_listener = true;
            }
            bool expired = false;
            if (a.wait_ms)
                expired = !before_deadline(listener_start, a.wait_ms);
            else
                yield_wait();
            a = step((struct input){ .event = a.retry, .code = a.code, .expired = expired });
            break;
        }
        case STOP:
            hard_stop(a);
        }
    }
}

#include <stdlib.h>
#if !defined(__wasi__)
#include <sys/stat.h>
#if defined(_WIN32)
#include <direct.h>
#endif
#endif

#if !defined(__APPLE__)
extern __typeof__(rl_report_stop) rl_report_stop __attribute__((weak));
#endif

static void standalone_stop(const char *kind, const char *summary)
{
    char text[1400];
    snprintf(text, sizeof text, "relift stop report 1\nkind: %s\nsummary: %s\nend of report\n", kind, summary);
    fputs(text, stderr);
#if !defined(__wasi__)
    const char *dir = getenv("RELIFT_REPORT_DIR");
    if (!dir || !*dir)
        dir = ".";
#if defined(_WIN32)
    _mkdir(dir);
    unsigned long pid = GetCurrentProcessId();
#else
    mkdir(dir, 0700);
    unsigned long pid = (unsigned long)getpid();
#endif
    for (unsigned i = 0; i < 100; i++) {
        char path[1300];
        int n = snprintf(path, sizeof path, "%s/relift-stop-%lu-%u.txt", dir, pid, i);
        if (n < 0 || (size_t)n >= sizeof path)
            return;
        FILE *f = fopen(path, "wx");
        if (f) {
            fputs(text, f);
            fclose(f);
            return;
        }
        if (errno != EEXIST)
            return;
    }
#endif
}

#if defined(__APPLE__)
__attribute__((weak)) int rl_report_stop(rl_ctx *c, const char *kind, const char *summary, const rl_miss_info *m,
                                        char *path, size_t n)
{
    (void)c;
    (void)m;
    if (path && n)
        path[0] = 0;
    standalone_stop(kind, summary);
    return -1;
}
#endif

_Noreturn void rl_check_fail(const char *kind, const char *what)
{
    if (rl_report_stop)
        rl_report_stop(NULL, kind, what, NULL, NULL, 0);
    else
        standalone_stop(kind, what);
    abort();
}

_Noreturn void rl_stop(const char *kind, const char *fmt, ...)
{
    char summary[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(summary, sizeof summary, fmt, ap);
    va_end(ap);
    if (rl_report_stop)
        rl_report_stop(NULL, kind, summary, NULL, NULL, 0);
    else
        standalone_stop(kind, summary);
    rl_finish_exit(RL_EXIT_SOFTWARE);
}

void rl_process_exit(uint32_t code) { (void)finish(REQUEST, code); }
int rl_finish_main(int status) { return finish(MAIN, (uint32_t)status); }
_Noreturn void rl_finish_exit(uint32_t code)
{
    (void)finish(TERMINAL, code);
    __builtin_unreachable();
}