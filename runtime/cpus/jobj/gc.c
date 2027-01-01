/**
 * @file gc.c
 * @brief The collector: a stop-the-world, non-moving mark-sweep over the heap region, the registry of environments
 * and the safepoint handshake that stops them for it.
 *
 * Roots: the reference slots of every class's statics, every class's mirror, the program's string constants (the
 * string cache), the global roots, the preallocated OutOfMemoryError, and per environment its pending exception, its
 * Thread object, the references jobj's own C code pinned, the words of its frame range (rl_j_frame_range) and what
 * cfg->scanner reports from its lifted frames. Both are conservative: a word is taken as a reference only when it is
 * the start of an allocated object.
 *
 * Tracing is precise: an instance's reference fields are rl_j_class.refs, an array's elements are traced when its
 * element class is not primitive. A class with RL_J_CLASS_WEAK does not trace lib->reference_referent; after marking,
 * referents nothing else reached are cleared. An ExceptionInInitializerError keeps the cause jobj recorded for it.
 * The intern table is weak: a String only the table holds is dropped from it and freed (string constants stay, the
 * string cache holds them).
 *
 * The sweep walks the region from its start to the bump pointer in address order, frees what was not marked, drops
 * the side-table entries of dead objects (stack traces, initializer causes, mirrors, monitors), deflates idle monitors
 * of live objects back to their lock word, and rebuilds the free list in address order with neighbouring free space
 * coalesced; free space that ends at the bump pointer lowers it instead.
 *
 * Handshake: a collection sets gc_requested and e->poll on every other environment, then waits until each is at a
 * safepoint (rl_j_safepoint) or outside Java code (rl_j_leave_java), without holding the registry's lock while it
 * waits. rl_j_enter_java waits while a collection runs. The same two places hold a thread rl_j_suspend_all stops, and a
 * safepoint is where rl_j_stop_all's throwable is raised and where the deterministic scheduler switches threads.
 *
 * Locks: a thread takes the heap, map and intern locks only in Java code and never across an allocation or a
 * safepoint, so the collector, which takes the heap and registry locks only once the world is stopped, never waits on
 * a thread that waits on it.
 */
#include "jobj_int.h"

#include "core.h"

#include <stdlib.h>
#include <string.h>

int jobj_env_add(rl_j_env *e)
{
    jobj_lock_take(&jobj_g.env_lock);
    uint32_t id = 0;
    for (uint32_t cand = 1; cand <= 0xFFFFu && !id; cand++) {
        bool used = false;
        for (uint32_t i = 0; i < jobj_g.env_count && !used; i++)
            used = jobj_g.envs[i]->priv->lock_id == cand;
        if (!used)
            id = cand;
    }
    if (!id || jobj_g.env_count == jobj_g.env_cap) {
        uint32_t cap = jobj_g.env_cap ? jobj_g.env_cap * 2 : 8;
        rl_j_env **n = id ? realloc(jobj_g.envs, cap * sizeof *n) : NULL;
        if (!n) {
            jobj_lock_give(&jobj_g.env_lock);
            return -1;
        }
        jobj_g.envs = n;
        jobj_g.env_cap = cap;
    }
    e->priv->lock_id = id;
    e->priv->env = e;
    e->priv->state = JOBJ_OUTSIDE;
    jobj_g.envs[jobj_g.env_count] = e;
    __atomic_store_n(&jobj_g.env_count, jobj_g.env_count + 1, __ATOMIC_RELEASE);
    jobj_lock_give(&jobj_g.env_lock);
    return 0;
}

static void unregister_env(rl_j_env *e, bool reap)
{
    jobj_lock_take(&jobj_g.env_lock);
    for (uint32_t i = 0; i < jobj_g.env_count; i++)
        if (jobj_g.envs[i] == e) {
            jobj_g.envs[i] = jobj_g.envs[jobj_g.env_count - 1];
            if (reap) {
                e->priv->zombie_next = jobj_g.zombies;
                jobj_g.zombies = e->priv;
            }
            __atomic_store_n(&jobj_g.env_count, jobj_g.env_count - 1, __ATOMIC_RELEASE);
            break;
        }
    jobj_lock_give(&jobj_g.env_lock);
}

void jobj_env_remove(rl_j_env *e) { unregister_env(e, true); }

void jobj_env_discard(rl_j_env *e) { unregister_env(e, false); }

static rl_j_env *env_find(uint32_t id, rl_j_ref thread)
{
    rl_j_env *found = NULL;
    jobj_lock_take(&jobj_g.env_lock);
    for (uint32_t i = 0; i < jobj_g.env_count && !found; i++) {
        rl_j_env *e = jobj_g.envs[i];
        if (id ? e->priv->lock_id == id : e->thread == thread)
            found = e;
    }
    jobj_lock_give(&jobj_g.env_lock);
    return found;
}

rl_j_env *jobj_env_by_lock_id(uint32_t id) { return id ? env_find(id, 0) : NULL; }

rl_j_env *jobj_env_by_thread(rl_j_ref thread) { return thread ? env_find(0, thread) : NULL; }

static bool gc_pending(void) { return __atomic_load_n(&jobj_g.gc_requested, __ATOMIC_SEQ_CST) != 0; }

static void set_state(rl_j_env *e, uint32_t s) { __atomic_store_n(&e->priv->state, s, __ATOMIC_SEQ_CST); }

static bool must_wait(rl_j_env *e) { return gc_pending() || jobj_held(e); }

/** @brief Waits while a collection runs or rl_j_suspend_all holds e. In deterministic mode only a host thread can
 * hold the running fiber (a fiber that suspends is the only one that runs), so it waits on the host clock. */
static void wait_released(rl_j_env *e)
{
    while (must_wait(e)) {
        if (jobj_g.det)
            rl_sleep_ns(1000000u);
        else
            jobj_park(e, rl_clock_ns() + 1000000u);
    }
}

void rl_j_safepoint(rl_j_env *e)
{
    __atomic_store_n(&e->poll, 0u, __ATOMIC_SEQ_CST);
    while (must_wait(e)) {
        set_state(e, JOBJ_AT_SAFEPOINT);
        wait_released(e);
        set_state(e, JOBJ_IN_JAVA);
    }
    if (jobj_g.det)
        jobj_det_safepoint(e);
    jobj_check_stop(e);
}

void rl_j_leave_java(rl_j_env *e) { set_state(e, JOBJ_OUTSIDE); }

void rl_j_enter_java(rl_j_env *e)
{
    for (;;) {
        set_state(e, JOBJ_IN_JAVA);
        if (!must_wait(e))
            return;
        set_state(e, JOBJ_OUTSIDE);
        wait_released(e);
    }
}

void jobj_world_stop(rl_j_env *self)
{
    __atomic_store_n(&jobj_g.gc_requested, 1u, __ATOMIC_SEQ_CST);
    for (uint32_t spin = 0;; spin++) {
        bool busy = false;
        jobj_lock_take(&jobj_g.env_lock);
        for (uint32_t i = 0; i < jobj_g.env_count; i++) {
            rl_j_env *o = jobj_g.envs[i];
            if (o == self)
                continue;
            __atomic_store_n(&o->poll, 1u, __ATOMIC_SEQ_CST);
            busy |= __atomic_load_n(&o->priv->state, __ATOMIC_SEQ_CST) == JOBJ_IN_JAVA;
        }
        jobj_lock_give(&jobj_g.env_lock);
        if (!busy)
            return;
        if (spin < 64)
            rl_host_yield();
        else
            rl_sleep_ns(100000u);
    }
}

void jobj_world_start(void)
{
    __atomic_store_n(&jobj_g.gc_requested, 0u, __ATOMIC_SEQ_CST);
    if (!jobj_g.det)
        jobj_unpark_all();
}

static bool marked(rl_j_ref r)
{
    uint32_t g = r / JOBJ_ALIGN;
    return (jobj_g.mark_bits[g / 64] >> (g % 64)) & 1u;
}

static void push(rl_j_ref r)
{
    if (jobj_g.mark_count == jobj_g.mark_cap) {
        uint32_t cap = jobj_g.mark_cap ? jobj_g.mark_cap * 2 : 1024;
        rl_j_ref *n = realloc(jobj_g.mark_stack, cap * sizeof *n);
        if (!n) {
            jobj_g.mark_overflow = true;
            return;
        }
        jobj_g.mark_stack = n;
        jobj_g.mark_cap = cap;
    }
    jobj_g.mark_stack[jobj_g.mark_count++] = r;
}

static void mark(rl_j_ref r)
{
    if (!jobj_is_object(r) || marked(r))
        return;
    uint32_t g = r / JOBJ_ALIGN;
    jobj_g.mark_bits[g / 64] |= 1ull << (g % 64);
    push(r);
}

static void trace(rl_j_ref r)
{
    const rl_j_class *c = rl_j_class_of(r);
    if (!c)
        return;
    if (c->flags & RL_J_CLASS_ARRAY) {
        if (!c->element || c->element->flags & RL_J_CLASS_PRIMITIVE)
            return;
        uint32_t n = jobj_get32(r, RL_J_ARRAY_LENGTH);
        for (uint32_t i = 0; i < n; i++)
            mark(jobj_get32(r, RL_J_ARRAY_DATA + i * 4u));
        return;
    }
    bool weak = (c->flags & RL_J_CLASS_WEAK) != 0;
    for (uint32_t i = 0; i < c->ref_count; i++) {
        if (weak && c->refs[i] == jobj_g.lib->reference_referent)
            continue;
        mark(jobj_get32(r, c->refs[i]));
    }
}

static void drain(void)
{
    for (;;) {
        while (jobj_g.mark_count)
            trace(jobj_g.mark_stack[--jobj_g.mark_count]);
        if (!jobj_g.mark_overflow)
            return;
        jobj_g.mark_overflow = false;
        for (rl_j_ref r = JOBJ_HEAP_START; r < jobj_g.top; r += JOBJ_ALIGN)
            if (jobj_is_object(r) && marked(r))
                trace(r);
    }
}

void rl_j_frame_range(rl_j_env *e, const void *lo, const void *const *top)
{
    e->priv->frame_lo = lo;
    e->priv->frame_top = lo ? top : NULL;
}

/** @brief Marks the words of e's frame range [lo, *top) that are object starts; a range whose top is below lo is
 * ignored (logged once in a build with RL_CHECKS). */
static void mark_frame_range(rl_j_env *e)
{
    const uint8_t *lo = e->priv->frame_lo;
    const void *const *top = e->priv->frame_top;
    if (!lo || !top)
        return;
    const uint8_t *hi = *top;
    if (hi < lo) {
#if defined(RL_CHECKS)
        static bool warned;
        if (!warned)
            rl_log(RL_LOG_WARN, "jobj", "frame range top below its start, ignored");
        warned = true;
#endif
        return;
    }
    uintptr_t p = ((uintptr_t)lo + 3u) & ~(uintptr_t)3u;
    for (; p + 4u <= (uintptr_t)hi; p += 4u) {
        uint32_t w;
        memcpy(&w, (const void *)p, sizeof w);
        mark(w);
    }
}

static void mark_roots(void)
{
    const rl_j_program *p = jobj_g.prog;
    for (uint32_t i = 0; i < p->class_count; i++) {
        const rl_j_class *c = p->classes[i];
        if (!c)
            continue;
        if (c->state)
            mark(c->state->mirror);
        if (!c->statics)
            continue;
        for (uint32_t k = 0; k < c->static_ref_count; k++) {
            rl_j_ref v;
            memcpy(&v, c->statics + c->static_refs[k], sizeof v);
            mark(v);
        }
    }
    for (uint32_t i = 0; i < p->string_count; i++)
        mark(jobj_g.string_cache[i]);
    for (uint32_t i = 0; i < jobj_g.root_cap; i++)
        if (jobj_g.roots[i])
            mark((rl_j_ref)jobj_g.roots[i]);
    mark(jobj_g.oome);
    mark(jobj_g.stop_exc);
    for (uint32_t i = 0; i < jobj_g.env_count; i++) {
        rl_j_env *e = jobj_g.envs[i];
        mark(e->exc);
        mark(e->thread);
        for (uint32_t k = 0; k < e->priv->pin_count; k++)
            mark(e->priv->pins[k]);
        mark_frame_range(e);
        if (jobj_g.cfg.scanner)
            jobj_g.cfg.scanner(e, mark);
    }
}

static void mark_causes(void)
{
    jobj_map *m = &jobj_g.causes;
    for (bool more = true; more;) {
        more = false;
        for (uint32_t i = 0; i < m->cap; i++)
            if (m->keys[i] && marked(m->keys[i]) && jobj_is_object((rl_j_ref)m->vals[i]) &&
                !marked((rl_j_ref)m->vals[i])) {
                mark((rl_j_ref)m->vals[i]);
                drain();
                more = true;
            }
    }
}

static void clear_weak(rl_j_ref r)
{
    const rl_j_class *c = rl_j_class_of(r);
    uint32_t off = jobj_g.lib->reference_referent;
    if (!c || !(c->flags & RL_J_CLASS_WEAK) || !off)
        return;
    rl_j_ref v = jobj_get32(r, off);
    if (v && !(jobj_is_object(v) && marked(v)))
        jobj_set32(r, off, 0);
}

static void settle_monitor(rl_j_ref r)
{
    uint32_t lw = jobj_get32(r, 4);
    if ((lw & JOBJ_LW_SHAPE_MASK) != JOBJ_LW_INFLATED)
        return;
    uint32_t idx = lw >> JOBJ_LW_INDEX_SHIFT;
    if (!jobj_monitor_idle(idx))
        return;
    uint32_t h = jobj_monitor_at(idx)->hash;
    jobj_set32(r, 4, h ? h << JOBJ_LW_HASH_SHIFT | JOBJ_LW_HASHED : 0u);
    jobj_monitor_free(idx);
}

static void sweep(void)
{
    uint32_t head = 0, tail = 0, run = 0, run_size = 0;
    rl_j_ref r = JOBJ_HEAP_START;
    uint32_t top = jobj_g.top;
    while (r < top) {
        uint32_t size;
        bool free_here;
        if (jobj_is_object(r)) {
            size = jobj_object_size(r);
            free_here = !marked(r);
            if (free_here) {
                uint32_t lw = jobj_get32(r, 4);
                if ((lw & JOBJ_LW_SHAPE_MASK) == JOBJ_LW_INFLATED)
                    jobj_monitor_free(lw >> JOBJ_LW_INDEX_SHIFT);
                uint32_t g = r / JOBJ_ALIGN;
                jobj_g.alloc_bits[g / 64] &= ~(1ull << (g % 64));
                jobj_g.used -= size;
            } else {
                clear_weak(r);
                settle_monitor(r);
            }
        } else {
            size = jobj_get32(r, 0);
            free_here = true;
        }
        if (free_here) {
            if (!run_size)
                run = r;
            run_size += size;
        } else if (run_size) {
            jobj_set32(run, 0, run_size);
            jobj_set32(run, 4, 0);
            if (tail)
                jobj_set32(tail, 4, run);
            else
                head = run;
            tail = run;
            run_size = 0;
        }
        r += size;
    }
    if (run_size)
        jobj_g.top = run;
    jobj_g.free_head = head;
}

static bool live_key(uint32_t key) { return jobj_is_object(key) && marked(key); }

static void free_trace(uint64_t v) { free((void *)(uintptr_t)v); }

static bool live_ref(rl_j_ref r) { return live_key(r); }

/** @brief Returns e to the state it collected from; back into Java code through rl_j_enter_java, so a collection
 * another thread started meanwhile does not see it in Java code too late. */
static void restore(rl_j_env *e, uint32_t before)
{
    if (!e)
        return;
    if (before == JOBJ_IN_JAVA)
        rl_j_enter_java(e);
    else
        set_state(e, before);
}

bool jobj_collect(rl_j_env *e)
{
    uint32_t seen = __atomic_load_n(&jobj_g.gc_count, __ATOMIC_ACQUIRE);
    uint32_t before = e ? e->priv->state : JOBJ_OUTSIDE;
    if (e)
        rl_j_leave_java(e);
    jobj_lock_take(&jobj_g.gc_lock);
    if (e)
        set_state(e, JOBJ_AT_SAFEPOINT);
    if (__atomic_load_n(&jobj_g.gc_count, __ATOMIC_ACQUIRE) != seen) {
        jobj_lock_give(&jobj_g.gc_lock);
        restore(e, before);
        return false;
    }
    jobj_world_stop(e);
    jobj_lock_take(&jobj_g.heap_lock);
    jobj_g.collecting = true;
    memset(jobj_g.mark_bits, 0, jobj_g.bit_words * sizeof *jobj_g.mark_bits);
    jobj_lock_take(&jobj_g.env_lock);
    mark_roots();
    jobj_lock_give(&jobj_g.env_lock);
    drain();
    mark_causes();
    jobj_map_filter(&jobj_g.traces, live_key, free_trace);
    jobj_map_filter(&jobj_g.causes, live_key, NULL);
    jobj_map_filter(&jobj_g.mirrors, live_key, NULL);
    jobj_intern_sweep(live_ref);
    sweep();
    jobj_g.mark_count = 0;
    jobj_g.collecting = false;
    jobj_lock_give(&jobj_g.heap_lock);
    __atomic_store_n(&jobj_g.gc_count, seen + 1, __ATOMIC_RELEASE);
    jobj_world_start();
    jobj_lock_give(&jobj_g.gc_lock);
    restore(e, before);
    return true;
}

void rl_j_gc(rl_j_env *e) { jobj_collect(e); }
