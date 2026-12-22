/** Exhaust the production transition relation, not a parallel implementation.
 * Build on Linux alongside boundary.py. Each edge is one critical section;
 * calls, flushes, pending signals and timeouts are separate scheduling points.
 */
#include "finish.c"
#include "input_record.c"
#include <assert.h>

static void guest0(void) {}
static void guest1(void) {}
static void sink(void) {}
static void hook(uint32_t status) { (void)status; }
static void listener(void *user, rl_window *w, int event) { (void)user; (void)w; (void)event; }

/* The recorder is disabled, so no port data or file should be accessed. */
const char *rl_setting_str(const char *key) { (void)key; return NULL; }
const char *rl_ports_id(uint32_t i) { (void)i; abort(); }
const char *rl_ports_control_id(const char *p, uint32_t i) { (void)p; (void)i; abort(); }
void rl_log(int level, const char *tag, const char *fmt, ...)
{
    (void)level; (void)tag; (void)fmt; abort();
}

struct path {
    struct machine m;
    unsigned guests, sinks, committed, first;
    bool signal, tried, in_hook, flushing;
    unsigned waiting;
    bool signal_request, in_sink;
    uint32_t queued;
    uintptr_t first_waiter;
    bool queued_main;
};
static unsigned long long edges, ends, resets, waits, expires, crt_calls, nested;
static unsigned phases;
static void visit(struct path p, unsigned left);

static void claim(struct path *p, void (*fn)(void))
{
    unsigned bit = fn == sink ? 1 : 2;
    assert(fn == sink || fn == rl_input_record_stop);
    assert(!(p->sinks & bit));
    p->sinks |= bit;
    if (fn == rl_input_record_stop) {
        g.tried = p->tried;
        fn();
        p->tried = g.tried;
    }
}

static void edge(struct path p, unsigned left, enum event e, uintptr_t who)
{
    ++edges;
    struct machine before = p.m;
    uint32_t code = e == SIGNAL || e == WATCHDOG ? 143 : 10 * left + who;
    struct action a = transition(&p.m, (struct input){ .event = e, .who = who, .code = code });
    phases |= 1u << p.m.phase;
    if (e == SIGNAL) {
        assert(!a.dispatch || (a.listener == listener && a.user == before.user));
        assert(a.arm && !p.signal && a.wait_ms == 17);
        p.signal = true;
        if (before.phase == CLEANUP_OWNED || before.phase == FINALIZING || before.phase == CRT_SHUTDOWN)
            assert(!a.dispatch);
    }
    if (who == 3 && e == REQUEST)
        p.signal_request = true;
    if (e == MAIN || e == TERMINAL) {
        if (before.phase == CRT_SHUTDOWN)
            ++crt_calls;
        if (before.phase == CLEANUP_OWNED && before.owner == who)
            ++nested;
        if ((before.phase == CLEANUP_OWNED || before.phase == FINALIZING) && before.owner != who) {
            assert(a.kind == WAIT && a.wait_ms && a.wait_ms <= 500);
            ++waits;
            if (!p.waiting) {
                p.queued = code;
                p.first_waiter = who;
                p.queued_main = e == MAIN;
            }
            p.waiting |= 1u << who;
        } else if (!p.committed) {
            p.first = code;
            ++p.committed;
        }
    }
    if (a.kind == CALL_GUEST) {
        unsigned bit = a.fn == guest0 ? 1 : 2;
        assert(a.fn == guest0 || a.fn == guest1);
        assert(!(p.guests & bit));
        p.guests |= bit;
    }
    if (a.kind == CALL_HOOK)
        p.in_hook = true;
    if (e == INTERCEPTED) {
        p.in_hook = false;
        if (p.waiting) {
            assert(p.m.owner == p.first_waiter && a.kind == NOTHING);
            assert(p.m.returning == p.queued_main);
            p.first = p.queued;
            ++p.committed;
        }
    }
    if (e == NEXT_GUEST && !before.hook && p.guests == 3 && a.kind != CALL_GUEST) {
        p.first = before.request;
        ++p.committed;
    }
    if (e == WATCHDOG || e == TIMEOUT) {
        ++expires;
        if (a.kind == WAIT_LISTENER)
            return;
        assert(a.kind == STOP);
        if (!p.committed) {
            p.first = e == TIMEOUT ? p.queued : 143;
            ++p.committed;
        }
    }
    if (e == CHECK_OWNER) {
        assert(a.kind == CONTINUE_SINK && who == p.first_waiter);
        p.waiting &= ~(1u << who);
    }
    if (a.kind == CALL_SINK) {
        assert(!p.in_sink && p.m.active == 1);
        p.in_sink = true;
        claim(&p, a.fn);
    }
    if (e == SINK_DONE) {
        assert(p.in_sink && !p.m.active);
        p.in_sink = false;
    }
    if (a.kind == FLUSH)
        p.flushing = true;
    if (p.m.phase == FINALIZING || p.m.phase == CRT_SHUTDOWN || p.m.phase == HARD_STOP)
        assert(p.committed == 1 && p.m.status == p.first);
    if (a.kind == STOP || a.kind == RETURN_MAIN) {
        assert(p.m.active == a.count + p.in_sink);
        for (unsigned i = 0; i < a.count; ++i)
            claim(&p, a.batch[i]);
        assert(p.committed == 1 && a.code == p.first);
        if (a.skip_drain)
            assert(a.kind == STOP && !a.count);
        else
            assert(p.sinks == 3 && !p.tried);
        ++ends;
        if (a.kind == STOP) {
            assert(p.m.phase == HARD_STOP);
            struct action again = transition(&p.m, (struct input){ .event = WATCHDOG, .code = 99 });
            assert(again.kind == STOP && again.code == p.first && !again.count);
            return;
        }
        assert(!p.signal && !p.waiting && before.returning);
        if (before.mobile) {
            assert(p.m.phase == DONE_RESET && !p.m.owner && !p.m.hook && !p.m.listener && !p.m.user);
            assert(!p.m.active && !p.m.pending && !p.m.queued && !p.m.request);
            assert(!p.m.nguest && !p.m.status && !p.m.watched && !p.m.dispatcher);
            for (unsigned i = 0; i < 8; ++i)
                assert(!p.m.guest[i]);
            struct action next = transition(&p.m, (struct input){ .event = SIGNAL, .code = 130 });
            assert(next.arm && next.dispatch && !next.listener && !next.user && next.wait_ms == 3000);
            ++resets;
            return;
        }
        assert(p.m.phase == CRT_SHUTDOWN);
    }
    visit(p, left - 1);
}

static void visit(struct path p, unsigned left)
{
    /* At the depth cut, still discharge every pending deadline, even if
     * the owner never takes another step. A signal is not needed to do so. */
    for (uintptr_t t = 1; t <= 2; ++t)
        if (p.waiting & (1u << t))
            edge(p, left + 1, TIMEOUT, t);
    if (p.signal)
        edge(p, left + 1, WATCHDOG, 3);
    if (!left)
        return;
    if (p.waiting & (1u << p.m.owner))
        edge(p, left, CHECK_OWNER, p.m.owner);
    if (!p.signal)
        edge(p, left, SIGNAL, 3);
    if (p.m.dispatcher && p.m.owner != 3) {
        edge(p, left, RELEASE, 3);
        if (!p.signal_request)
            edge(p, left, REQUEST, 3); /* listener calls process exit */
    }
    for (uintptr_t t = 1; t <= 3; ++t) {
        if ((p.waiting & (1u << t)) || (t == 3 && p.m.owner != t))
            continue;
        if (t == p.m.owner) {
            if (p.m.phase == CLEANUP_OWNED)
                edge(p, left, p.in_hook ? INTERCEPTED : NEXT_GUEST, t);
            if (p.m.phase == FINALIZING)
                edge(p, left, p.flushing ? FLUSHED : p.in_sink ? SINK_DONE : NEXT_SINK, t);
        }
        edge(p, left, REQUEST, t);
        edge(p, left, MAIN, t);
        edge(p, left, TERMINAL, t);
    }
}

int main(void)
{
    for (unsigned mode = 0; mode < 4; ++mode) {
        struct path p = { .m.mobile = mode & 1, .tried = true };
        phases |= 1u << p.m.phase;
        transition(&p.m, (struct input){ .event = SET_GRACE, .code = 17 });
        transition(&p.m, (struct input){ .event = SET_LISTENER, .listener = listener, .user = &p });
        if (mode & 2)
            transition(&p.m, (struct input){ .event = SET_HOOK, .hook = hook });
        transition(&p.m, (struct input){ .event = ADD_GUEST, .fn = guest0 });
        transition(&p.m, (struct input){ .event = ADD_GUEST, .fn = guest0 });
        transition(&p.m, (struct input){ .event = ADD_GUEST, .fn = guest1 });
        assert(p.m.nguest == 2);
        /* Reach the real disabled-recorder state, including registration. */
        process = p.m;
        g.tried = false;
        assert(!open_locked() && g.tried);
        p.tried = g.tried;
        p.m = process;
        assert(p.m.nsinks == 1 && p.m.sinks[0] == rl_input_record_stop);
        transition(&p.m, (struct input){ .event = ADD_SINK, .fn = sink });
        assert(p.m.phase == RUNNING && p.m.user == &p && p.m.listener == listener);
        visit(p, 8);
    }
    assert(phases == 127 && ends && resets && waits && expires && crt_calls && nested);
    printf("depth=8 edges=%llu completed=%llu resets=%llu waits=%llu expiries=%llu CRT=%llu nested=%llu\n",
           edges, ends, resets, waits, expires, crt_calls, nested);
}