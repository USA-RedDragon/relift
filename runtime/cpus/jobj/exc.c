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
    rl_j_fill_stack_trace(e, x);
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

/** @brief The frames a walk collected so far. */
typedef struct trace_build {
    jobj_trace *t;
    uint32_t cap;
    bool failed;
} trace_build;

static void add_frame(void *user, const rl_j_class *cls, const char *method, const char *file, int32_t line)
{
    trace_build *b = user;
    if (b->failed)
        return;
    if (!b->t || b->t->count == b->cap) {
        uint32_t cap = b->cap ? b->cap * 2 : 16;
        jobj_trace *n = realloc(b->t, sizeof *n + cap * sizeof n->frames[0]);
        if (!n) {
            b->failed = true;
            return;
        }
        if (!b->t)
            n->count = 0;
        b->t = n;
        b->cap = cap;
    }
    b->t->frames[b->t->count++] = (jobj_frame){ cls, method, file, line };
}

void rl_j_fill_stack_trace(rl_j_env *e, rl_j_ref throwable)
{
    if (throwable == 0)
        return;
    uint64_t old;
    jobj_lock_take(&jobj_g.map_lock);
    if (jobj_map_get(&jobj_g.traces, throwable, &old)) {
        free((void *)(uintptr_t)old);
        jobj_map_del(&jobj_g.traces, throwable);
    }
    jobj_lock_give(&jobj_g.map_lock);
    if (!jobj_g.cfg.walker)
        return;
    trace_build b = { 0 };
    jobj_g.cfg.walker(e, add_frame, &b);
    if (!b.t)
        return;
    jobj_lock_take(&jobj_g.map_lock);
    bool kept = !b.failed && jobj_map_put(&jobj_g.traces, throwable, (uint64_t)(uintptr_t)b.t);
    jobj_lock_give(&jobj_g.map_lock);
    if (!kept)
        free(b.t);
}

const jobj_trace *jobj_stack_trace(rl_j_ref t)
{
    uint64_t v;
    jobj_lock_take(&jobj_g.map_lock);
    bool found = jobj_map_get(&jobj_g.traces, t, &v);
    jobj_lock_give(&jobj_g.map_lock);
    return found ? (const jobj_trace *)(uintptr_t)v : NULL;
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
        e->exc = jobj_g.oome;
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
        e->exc = jobj_g.oome;
        return 0;
    }
    rl_j_ref a = rl_j_array_new(e, jobj_g.lib->array_b, (int32_t)n);
    if (!a)
        return 0;
    if (n)
        memcpy(jobj_g.base + a + RL_J_ARRAY_DATA, data, n);
    return a;
}
