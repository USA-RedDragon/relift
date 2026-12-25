/**
 * @file exc.c
 * @brief Exceptions: throwing, the exceptions jobj makes itself, catch-clause matching and stack traces.
 */
#include "jobj_int.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

void rl_j_throw(rl_j_env *e, rl_j_ref exc)
{
    if (exc == 0) {
        rl_j_throw_npe(e);
        return;
    }
    e->exc = exc;
}

void rl_j_throw_new(rl_j_env *e, const rl_j_class *cls, const char *msg)
{
    e->exc = 0;
    if (!rl_j_class_ready(cls)) {
        rl_j_class_init(e, cls);
        if (e->exc)
            return;
    }
    rl_j_ref x = jobj_alloc(e, cls, cls->size);
    if (!x)
        return;
    if (msg && jobj_g.lib->throwable_message) {
        jobj_pin(e, x);
        rl_j_ref s = rl_j_string_mutf8(e, msg, (uint32_t)strlen(msg));
        jobj_unpin(e, 1);
        if (!s) {
            jobj_free(x);
            return;
        }
        jobj_set32(x, jobj_g.lib->throwable_message, s);
    }
    e->exc = x;
}

void jobj_throw_fmt(rl_j_env *e, const rl_j_class *cls, const char *fmt, ...)
{
    char msg[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    rl_j_throw_new(e, cls, msg);
}

void rl_j_throw_npe(rl_j_env *e) { rl_j_throw_new(e, jobj_g.lib->null_pointer, NULL); }

void rl_j_throw_arith(rl_j_env *e) { rl_j_throw_new(e, jobj_g.lib->arithmetic, "/ by zero"); }

void rl_j_throw_index(rl_j_env *e, int32_t index, int32_t length)
{
    jobj_throw_fmt(e, jobj_g.lib->array_index, "length=%d; index=%d", (int)length, (int)index);
}

void rl_j_throw_linkage(rl_j_env *e, enum rl_j_linkage kind, const char *name)
{
    const rl_j_library *l = jobj_g.lib;
    const rl_j_class *c;
    switch (kind) {
    case RL_J_NO_CLASS:
        c = l->no_class_def_found;
        break;
    case RL_J_NO_FIELD:
        c = l->no_such_field;
        break;
    case RL_J_NO_METHOD:
        c = l->no_such_method;
        break;
    case RL_J_ABSTRACT_METHOD:
        c = l->abstract_method;
        break;
    case RL_J_ILLEGAL_ACCESS:
        c = l->illegal_access;
        break;
    case RL_J_INSTANTIATION:
        c = l->instantiation;
        break;
    case RL_J_INCOMPATIBLE_CLASS_CHANGE:
    default:
        c = l->incompatible_class_change;
        break;
    }
    rl_j_throw_new(e, c, name);
}

bool rl_j_exception_is(rl_j_env *e, const rl_j_class *cls)
{
    return e->exc != 0 && e->exc != jobj_g.stop_exc && jobj_assignable(rl_j_class_of(e->exc), cls);
}

void jobj_throw_oome(rl_j_env *e)
{
    rl_j_ref x = jobj_g.oome;
    uint64_t old;
    jobj_lock_take(&jobj_g.map_lock);
    if (x && jobj_map_get(&jobj_g.traces, x, &old)) {
        free((void *)(uintptr_t)old);
        jobj_map_del(&jobj_g.traces, x);
    }
    jobj_lock_give(&jobj_g.map_lock);
    e->exc = x;
}

/** @brief Frames the walker reported, innermost first, at most JOBJ_TRACE_MAX. */
typedef struct walk_buf {
    jobj_frame *frames;
    uint32_t count;
    uint32_t cap;
} walk_buf;

static void add_frame(void *user, const rl_j_class *cls, const char *method, const char *file, int32_t line)
{
    walk_buf *b = user;
    if (b->count == JOBJ_TRACE_MAX)
        return;
    if (b->count == b->cap) {
        uint32_t cap = b->cap ? b->cap * 2 : 16;
        jobj_frame *n = realloc(b->frames, cap * sizeof *n);
        if (!n)
            return;
        b->frames = n;
        b->cap = cap;
    }
    b->frames[b->count++] = (jobj_frame){ cls, method, file, line, NULL };
}

static walk_buf walk(rl_j_env *e)
{
    walk_buf b = { 0 };
    if (jobj_g.cfg.walker)
        jobj_g.cfg.walker(e, add_frame, &b);
    return b;
}

static int32_t site_line(const rl_j_site *site)
{
    const rl_j_method_info *m = site->method;
    if (!m || !m->lines || !m->line_count || site->pos < m->lines[0])
        return -1;
    uint32_t lo = 0, hi = m->line_count;
    while (hi - lo > 1) {
        uint32_t mid = lo + (hi - lo) / 2;
        if (m->lines[2 * mid] <= site->pos)
            lo = mid;
        else
            hi = mid;
    }
    return (int32_t)m->lines[2 * lo + 1];
}

static jobj_frame site_frame(const rl_j_site *site)
{
    const rl_j_method_info *m = site->method;
    return (jobj_frame){ m ? m->cls : NULL, m ? m->name : NULL, m ? m->file : NULL, site_line(site), m };
}

/** @brief t's trace with room for n more frames (up to JOBJ_TRACE_MAX); with map_lock held. NULL when memory fails. */
static jobj_trace *trace_room(rl_j_ref t, uint32_t n)
{
    uint64_t v;
    jobj_trace *tr = jobj_map_get(&jobj_g.traces, t, &v) ? (jobj_trace *)(uintptr_t)v : NULL;
    uint32_t count = tr ? tr->count : 0, want = count + n;
    if (want > JOBJ_TRACE_MAX)
        want = JOBJ_TRACE_MAX;
    if (tr && want <= tr->cap)
        return tr;
    uint32_t cap = tr && tr->cap ? tr->cap : 8;
    while (cap < want)
        cap *= 2;
    if (cap > JOBJ_TRACE_MAX)
        cap = JOBJ_TRACE_MAX;
    jobj_trace *grown = realloc(tr, sizeof *grown + cap * sizeof grown->frames[0]);
    if (!grown)
        return tr;
    if (!tr) {
        grown->count = 0;
        grown->closed = false;
    }
    grown->cap = cap;
    if (grown != tr && !jobj_map_put(&jobj_g.traces, t, (uint64_t)(uintptr_t)grown)) {
        if (!tr) {
            free(grown);
            return NULL;
        }
        jobj_map_del(&jobj_g.traces, t);
        free(grown);
        return NULL;
    }
    return grown;
}

static void trace_push(jobj_trace *tr, const jobj_frame *f)
{
    if (tr && tr->count < tr->cap)
        tr->frames[tr->count++] = *f;
}

/**
 * @brief Records site on t's trace when it is open. A handler's site (at_catch) is added only when the trace is
 * empty or its newest frame is another method: every activation records its own site before a handler runs (its
 * throw or the call that returned pending), so the handler's method is already its newest frame at the Java line.
 * At a catch the walker's frames that called site's method complete the trace, which then closes.
 */
static void trace_site(rl_j_env *e, rl_j_ref t, const rl_j_site *site, bool at_catch)
{
    if (!t)
        return;
    walk_buf w = { 0 };
    if (at_catch && jobj_g.cfg.walker) {
        uint64_t v;
        jobj_lock_take(&jobj_g.map_lock);
        bool closed = jobj_map_get(&jobj_g.traces, t, &v) && ((jobj_trace *)(uintptr_t)v)->closed;
        jobj_lock_give(&jobj_g.map_lock);
        if (!closed)
            w = walk(e);
    }
    jobj_lock_take(&jobj_g.map_lock);
    uint64_t v;
    jobj_trace *tr = jobj_map_get(&jobj_g.traces, t, &v) ? (jobj_trace *)(uintptr_t)v : NULL;
    if (!tr || !tr->closed) {
        bool add = site && (!at_catch || !tr || !tr->count || tr->frames[tr->count - 1].info != site->method);
        tr = trace_room(t, (add ? 1u : 0u) + (w.count ? w.count - 1 : 0) + (at_catch ? 1u : 0u));
        if (add) {
            jobj_frame f = site_frame(site);
            trace_push(tr, &f);
        }
        for (uint32_t i = 1; i < w.count; i++)
            trace_push(tr, &w.frames[i]);
        if (tr && at_catch)
            tr->closed = true;
    }
    jobj_lock_give(&jobj_g.map_lock);
    free(w.frames);
}

void rl_j_throw_at(rl_j_env *e, rl_j_ref exc, const rl_j_site *site)
{
    if (exc == 0)
        rl_j_throw_npe(e);
    else
        e->exc = exc;
    trace_site(e, e->exc, site, false);
}

void rl_j_unwind_site(rl_j_env *e, const rl_j_site *site) { trace_site(e, e->exc, site, false); }

rl_j_ref rl_j_catch_site(rl_j_env *e, const rl_j_site *site)
{
    rl_j_ref x = e->exc;
    if (!x)
        return 0;
    jobj_pin(e, x);
    trace_site(e, x, site, true);
    jobj_unpin(e, 1);
    e->exc = 0;
    return x;
}

void rl_j_fill_stack_trace(rl_j_env *e, rl_j_ref throwable)
{
    if (throwable == 0)
        return;
    walk_buf w = walk(e);
    uint64_t old;
    jobj_lock_take(&jobj_g.map_lock);
    if (jobj_map_get(&jobj_g.traces, throwable, &old)) {
        free((void *)(uintptr_t)old);
        jobj_map_del(&jobj_g.traces, throwable);
    }
    if (jobj_g.cfg.walker) {
        jobj_trace *tr = trace_room(throwable, w.count);
        for (uint32_t i = 0; i < w.count; i++)
            trace_push(tr, &w.frames[i]);
        if (tr)
            tr->closed = true;
    }
    jobj_lock_give(&jobj_g.map_lock);
    free(w.frames);
}

const jobj_trace *jobj_stack_trace(rl_j_ref t)
{
    uint64_t v;
    jobj_lock_take(&jobj_g.map_lock);
    bool found = jobj_map_get(&jobj_g.traces, t, &v);
    jobj_lock_give(&jobj_g.map_lock);
    return found ? (const jobj_trace *)(uintptr_t)v : NULL;
}

void jobj_frame_text(const jobj_frame *f, char *buf, size_t cap)
{
    char cname[256] = "Unknown";
    if (f->cls)
        jobj_dotted_name(f->cls, cname, sizeof cname);
    const char *m = f->method ? f->method : "unknown";
    if (f->file && f->line >= 0)
        snprintf(buf, cap, "%s.%s(%s:%d)", cname, m, f->file, (int)f->line);
    else if (f->file)
        snprintf(buf, cap, "%s.%s(%s)", cname, m, f->file);
    else if (f->line == -2)
        snprintf(buf, cap, "%s.%s(Native Method)", cname, m);
    else
        snprintf(buf, cap, "%s.%s(Unknown Source)", cname, m);
}

void jobj_print_trace(rl_j_ref t, void (*line)(void *user, const char *text), void *user)
{
    char name[256], msg[256] = "", text[640];
    jobj_dotted_name(rl_j_class_of(t), name, sizeof name);
    uint32_t off = jobj_g.lib->throwable_message;
    rl_j_ref m = off ? jobj_get32(t, off) : 0;
    if (m)
        rl_j_string_mutf8_into(m, msg, sizeof msg);
    snprintf(text, sizeof text, "%s%s%s", name, m ? ": " : "", msg);
    line(user, text);
    jobj_lock_take(&jobj_g.map_lock);
    uint64_t v;
    const jobj_trace *tr = jobj_map_get(&jobj_g.traces, t, &v) ? (const jobj_trace *)(uintptr_t)v : NULL;
    uint32_t n = tr ? tr->count : 0;
    jobj_frame *copy = n ? malloc(n * sizeof *copy) : NULL;
    if (copy)
        memcpy(copy, tr->frames, n * sizeof *copy);
    jobj_lock_give(&jobj_g.map_lock);
    for (uint32_t i = 0; copy && i < n; i++) {
        char frame[600];
        jobj_frame_text(&copy[i], frame, sizeof frame);
        snprintf(text, sizeof text, "\tat %s", frame);
        line(user, text);
    }
    free(copy);
}

rl_j_ref rl_j_resource(rl_j_env *e, rl_j_ref name)
{
    if (name == 0) {
        rl_j_throw_npe(e);
        return 0;
    }
    if (!jobj_g.cfg.resource)
        return 0;
    size_t len = rl_j_string_mutf8_into(name, NULL, 0);
    char *buf = malloc(len + 1);
    if (!buf) {
        jobj_throw_oome(e);
        return 0;
    }
    rl_j_string_mutf8_into(name, buf, len + 1);
    const uint8_t *data = NULL;
    size_t n = 0;
    bool found = jobj_g.cfg.resource(jobj_g.cfg.resource_user, buf, &data, &n);
    free(buf);
    if (!found)
        return 0;
    if (n > INT32_MAX) {
        jobj_throw_oome(e);
        return 0;
    }
    rl_j_ref a = rl_j_array_new(e, jobj_g.lib->array_b, (int32_t)n);
    if (!a)
        return 0;
    if (n)
        memcpy(jobj_g.base + a + RL_J_ARRAY_DATA, data, n);
    return a;
}
