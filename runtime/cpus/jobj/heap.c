/**
 * @file heap.c
 * @brief jobj's start, the heap region and its allocator (an address-ordered first-fit free list over a bump region;
 * the collector rebuilds the list with neighbouring free space coalesced), the object-start bitmap, heap accounting,
 * global roots and the small hash map the other files share.
 */
#include "jobj_int.h"

#include "core.h"

#include <relift/settings.h>

#include <stdlib.h>
#include <string.h>

jobj_state jobj_g;

static _Thread_local rl_j_env *jobj_cur;

/** @brief The reservation granule: covers every host and guest page size relift runs with. */
#define JOBJ_RESERVE_GRANULE (1ull << 20)

static rl_vm jobj_vm;

static bool reserve_region(uint64_t limit)
{
    uint64_t size = (limit + JOBJ_RESERVE_GRANULE - 1) & ~(JOBJ_RESERVE_GRANULE - 1);
    if (rl_core_guest() && rl_vm_init_size(&jobj_vm, size, 0) == 0) {
        if (rl_vm_set(&jobj_vm, 0, size, RL_VM_RW, 0, RL_VM_FRESH) == 0) {
            jobj_g.base = jobj_vm.base;
            return true;
        }
        rl_vm_destroy(&jobj_vm);
    }
    jobj_g.owned = calloc(1, (size_t)limit);
    jobj_g.base = jobj_g.owned;
    return jobj_g.base != NULL;
}

static const rl_j_class *find_or_null(const char *name) { return jobj_find_class(name, strlen(name)); }

static uint32_t name_hash(const char *s, size_t n)
{
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++)
        h = (h ^ (uint8_t)s[i]) * 16777619u;
    return h;
}

static bool build_names(void)
{
    const rl_j_program *p = jobj_g.prog;
    uint32_t cap = 16;
    while (cap < p->class_count * 2u + 2u)
        cap <<= 1;
    jobj_g.names = calloc(cap, sizeof *jobj_g.names);
    if (!jobj_g.names)
        return false;
    jobj_g.names_cap = cap;
    for (uint32_t i = 0; i < p->class_count; i++) {
        const rl_j_class *c = p->classes[i];
        if (!c || !c->name)
            continue;
        uint32_t h = name_hash(c->name, strlen(c->name)) & (cap - 1);
        while (jobj_g.names[h])
            h = (h + 1) & (cap - 1);
        jobj_g.names[h] = i + 1;
    }
    return true;
}

const rl_j_class *jobj_find_class(const char *name, size_t len)
{
    if (!jobj_g.names)
        return NULL;
    uint32_t cap = jobj_g.names_cap;
    uint32_t h = name_hash(name, len) & (cap - 1);
    while (jobj_g.names[h]) {
        const rl_j_class *c = jobj_g.prog->classes[jobj_g.names[h] - 1];
        if (strlen(c->name) == len && memcmp(c->name, name, len) == 0)
            return c;
        h = (h + 1) & (cap - 1);
    }
    return NULL;
}

static bool library_complete(const rl_j_library *l)
{
    const rl_j_class *const need[] = {
        l->object, l->string, l->klass, l->thread, l->throwable, l->weak_reference, l->array_z, l->array_b,
        l->array_c, l->array_s, l->array_i, l->array_j, l->array_f, l->array_d, l->null_pointer, l->arithmetic,
        l->array_index, l->array_store, l->class_cast, l->negative_size, l->out_of_memory, l->illegal_monitor_state,
        l->interrupted, l->illegal_thread_state, l->class_not_found, l->no_class_def_found, l->no_such_field,
        l->no_such_method, l->abstract_method, l->incompatible_class_change, l->illegal_access, l->instantiation,
        l->exception_in_initializer, l->stack_overflow,
    };
    for (size_t i = 0; i < sizeof need / sizeof need[0]; i++)
        if (!need[i])
            return false;
    switch (l->string_layout) {
    case RL_J_STRING_CHARS:
        return l->string_value != 0;
    case RL_J_STRING_BYTES_CODER:
        return l->string_value != 0 && l->string_coder != 0;
    case RL_J_STRING_INLINE:
        return l->string_count != 0 && l->string_data >= RL_J_HEADER;
    default:
        return false;
    }
}

int rl_j_init(const rl_j_program *p, const rl_j_config *cfg)
{
    if (jobj_g.prog || !p || !cfg || !p->lib || !library_complete(p->lib))
        return -1;
    uint64_t limit = cfg->heap_limit & ~(uint64_t)(JOBJ_ALIGN - 1);
    if (limit < 256 || limit > 0xFFFFFFF8ull)
        return -1;
    memset(&jobj_g, 0, sizeof jobj_g);
    jobj_g.prog = p;
    jobj_g.lib = p->lib;
    jobj_g.cfg = *cfg;
    jobj_g.limit = (uint32_t)limit;
    if (cfg->heap_base)
        jobj_g.base = cfg->heap_base;
    else if (!reserve_region(limit))
        goto fail;
    jobj_g.bit_words = (uint32_t)((limit / JOBJ_ALIGN + 63) / 64);
    jobj_g.alloc_bits = calloc(jobj_g.bit_words, sizeof *jobj_g.alloc_bits);
    jobj_g.mark_bits = calloc(jobj_g.bit_words, sizeof *jobj_g.mark_bits);
    if (!jobj_g.alloc_bits || !jobj_g.mark_bits)
        goto fail;
    jobj_g.top = JOBJ_HEAP_START;
    jobj_g.used = JOBJ_HEAP_START;
    jobj_g.hash_state = 0x2545F491u;
    jobj_g.string_cache = calloc(p->string_count ? p->string_count : 1, sizeof *jobj_g.string_cache);
    if (!jobj_g.string_cache || !build_names())
        goto fail;
    jobj_g.cloneable = find_or_null("java/lang/Cloneable");
    jobj_g.serializable = find_or_null("java/io/Serializable");
    jobj_g.error = find_or_null("java/lang/Error");
    jobj_g.clone_not_supported = find_or_null("java/lang/CloneNotSupportedException");
    jobj_g.instantiation_exc = find_or_null("java/lang/InstantiationException");
    jobj_g.illegal_access_exc = find_or_null("java/lang/IllegalAccessException");
    jobj_g.illegal_argument = find_or_null("java/lang/IllegalArgumentException");
    jobj_declare_settings();
    jobj_g.det = cfg->sched == RL_J_SCHED_DETERMINISTIC ||
                 (cfg->sched == RL_J_SCHED_SETTING && rl_setting_enum("jobj.sched") == 1);
    jobj_g.epoch_ms = cfg->epoch_set ? (uint64_t)(cfg->epoch_ms < 0 ? 0 : cfg->epoch_ms)
                                     : (uint64_t)rl_setting_int("jobj.epoch_ms");
    rl_j_env *e = &jobj_g.main_env;
    e->priv = &jobj_g.main_priv;
    jobj_g.main_priv.handle = 1;
    jobj_g.main_priv.kind = JOBJ_KIND_MAIN;
    jobj_g.main_priv.priority = 5;
    if (jobj_g.det && !jobj_det_init())
        goto fail;
    jobj_g.next_handle = 2;
    jobj_g.thread_count = 1;
    if (jobj_env_add(e) != 0)
        goto fail;
    jobj_g.main_priv.state = JOBJ_IN_JAVA;
    jobj_cur = e;
    jobj_g.oome = jobj_alloc(e, jobj_g.lib->out_of_memory, jobj_g.lib->out_of_memory->size);
    if (!jobj_g.oome)
        goto fail;
    jobj_g.stop_exc = jobj_alloc(e, jobj_g.lib->throwable, jobj_g.lib->throwable->size);
    if (!jobj_g.stop_exc)
        goto fail;
    e->thread = jobj_alloc(e, jobj_g.lib->thread, jobj_g.lib->thread->size);
    if (!e->thread)
        goto fail;
    if (jobj_g.lib->thread_handle)
        jobj_set32(e->thread, jobj_g.lib->thread_handle, jobj_g.main_priv.handle);
    return 0;
fail:
    free(jobj_g.string_cache);
    free(jobj_g.names);
    free(jobj_g.alloc_bits);
    free(jobj_g.mark_bits);
    free(jobj_g.envs);
    free(jobj_g.owned);
    if (jobj_vm.base)
        rl_vm_destroy(&jobj_vm);
    jobj_cur = NULL;
    memset(&jobj_g, 0, sizeof jobj_g);
    return -1;
}

rl_j_env *rl_j_main_env(void) { return jobj_g.prog ? &jobj_g.main_env : NULL; }

rl_j_env *rl_j_current(void) { return jobj_cur; }

void jobj_set_current(rl_j_env *e) { jobj_cur = e; }

static const char *const sched_choices[] = { "free", "deterministic" };

static const rl_setting_def jobj_settings[] = {
    {
        .key = "jobj.sched",
        .type = RL_SETTING_ENUM,
        .label = "Java thread scheduling",
        .description = "free runs Java threads on host threads; deterministic runs them all on one host thread with "
                       "a virtual clock, so a run with the same input repeats exactly",
        .apply = RL_APPLY_START,
        .def_int = 0,
        .choices = sched_choices,
        .nchoices = 2,
        .audience = RL_AUDIENCE_DEBUG,
    },
    {
        .key = "jobj.epoch_ms",
        .type = RL_SETTING_INT,
        .label = "Java clock start",
        .description = "In deterministic scheduling, the Java clock's start in milliseconds since 1970",
        .apply = RL_APPLY_START,
        .def_int = 0,
        .min_int = 0,
        .max_int = INT64_MAX / 2,
        .audience = RL_AUDIENCE_DEBUG,
    },
};

void jobj_declare_settings(void) { rl_settings_declare(jobj_settings, sizeof jobj_settings / sizeof jobj_settings[0]); }

uint8_t *rl_j_heap_base(void) { return jobj_g.base; }

const rl_j_class *rl_j_class_at(uint32_t id)
{
    return id < jobj_g.prog->class_count ? jobj_g.prog->classes[id] : NULL;
}

uint64_t jobj_array_bytes(const rl_j_class *cls, uint64_t n)
{
    uint64_t es = cls->element_size ? cls->element_size : 4;
    if (n > (UINT64_MAX - RL_J_ARRAY_DATA - JOBJ_ALIGN) / es)
        return UINT64_MAX;
    return (RL_J_ARRAY_DATA + n * es + JOBJ_ALIGN - 1) & ~(uint64_t)(JOBJ_ALIGN - 1);
}

uint32_t jobj_object_size(rl_j_ref r)
{
    const rl_j_class *c = rl_j_class_of(r);
    if (c->flags & RL_J_CLASS_ARRAY)
        return (uint32_t)jobj_array_bytes(c, jobj_get32(r, RL_J_ARRAY_LENGTH));
    if (c == jobj_g.lib->string && jobj_g.lib->string_layout == RL_J_STRING_INLINE)
        return (uint32_t)jobj_inline_string_bytes(jobj_get32(r, jobj_g.lib->string_count));
    return (c->size + JOBJ_ALIGN - 1) & ~(JOBJ_ALIGN - 1);
}

static void set_bit(uint64_t *bits, rl_j_ref r, bool on)
{
    uint32_t g = r / JOBJ_ALIGN;
    if (on)
        bits[g / 64] |= 1ull << (g % 64);
    else
        bits[g / 64] &= ~(1ull << (g % 64));
}

bool jobj_is_object(rl_j_ref r)
{
    if (r < JOBJ_HEAP_START || r % JOBJ_ALIGN || r >= jobj_g.top)
        return false;
    uint32_t g = r / JOBJ_ALIGN;
    return (jobj_g.alloc_bits[g / 64] >> (g % 64)) & 1u;
}

static rl_j_ref take_block(uint32_t size)
{
    uint32_t prev = 0, cur = jobj_g.free_head;
    while (cur) {
        uint32_t bsize = jobj_get32(cur, 0), next = jobj_get32(cur, 4);
        if (bsize >= size) {
            uint32_t rest = bsize - size;
            uint32_t link = next;
            if (rest) {
                link = cur + size;
                jobj_set32(link, 0, rest);
                jobj_set32(link, 4, next);
            }
            if (prev)
                jobj_set32(prev, 4, link);
            else
                jobj_g.free_head = link;
            return cur;
        }
        prev = cur;
        cur = next;
    }
    if (size <= jobj_g.limit - jobj_g.top) {
        rl_j_ref r = jobj_g.top;
        jobj_g.top += size;
        return r;
    }
    return 0;
}

rl_j_ref jobj_alloc(rl_j_env *e, const rl_j_class *cls, uint64_t size)
{
    if (size < RL_J_HEADER)
        size = RL_J_HEADER;
    size = (size + JOBJ_ALIGN - 1) & ~(uint64_t)(JOBJ_ALIGN - 1);
    rl_j_ref r = 0;
    for (int attempt = 0; attempt < 2 && !r; attempt++) {
        if (attempt && (!e || jobj_g.collecting || !jobj_g.oome))
            break;
        if (attempt)
            jobj_collect(e);
        jobj_lock_take(&jobj_g.heap_lock);
        if (size <= jobj_g.limit && jobj_g.used + jobj_g.reserved + size <= jobj_g.limit)
            r = take_block((uint32_t)size);
        if (r) {
            memset(jobj_g.base + r, 0, (size_t)size);
            jobj_set32(r, 0, cls->id);
            set_bit(jobj_g.alloc_bits, r, true);
            jobj_g.used += size;
        }
        jobj_lock_give(&jobj_g.heap_lock);
    }
    if (!r) {
        if (e)
            jobj_throw_oome(e);
        return 0;
    }
    return r;
}

void jobj_free(rl_j_ref r)
{
    jobj_lock_take(&jobj_g.heap_lock);
    uint32_t size = jobj_object_size(r);
    uint32_t lw = jobj_get32(r, 4);
    if ((lw & JOBJ_LW_SHAPE_MASK) == JOBJ_LW_INFLATED)
        jobj_monitor_free(lw >> JOBJ_LW_INDEX_SHIFT);
    set_bit(jobj_g.alloc_bits, r, false);
    jobj_g.used -= size;
    if (r + size == jobj_g.top) {
        jobj_g.top = r;
    } else {
        jobj_set32(r, 0, size);
        jobj_set32(r, 4, jobj_g.free_head);
        jobj_g.free_head = r;
    }
    jobj_lock_give(&jobj_g.heap_lock);
}

uint64_t rl_j_heap_free(void) { return jobj_g.limit - jobj_g.used - jobj_g.reserved; }

uint64_t rl_j_heap_total(void) { return jobj_g.limit; }

static bool try_reserve(uint64_t bytes)
{
    jobj_lock_take(&jobj_g.heap_lock);
    bool ok = bytes <= rl_j_heap_free();
    if (ok)
        jobj_g.reserved += bytes;
    jobj_lock_give(&jobj_g.heap_lock);
    return ok;
}

bool rl_j_heap_reserve(rl_j_env *e, uint64_t bytes)
{
    if (try_reserve(bytes))
        return true;
    jobj_collect(e);
    if (try_reserve(bytes))
        return true;
    jobj_throw_oome(e);
    return false;
}

void rl_j_heap_release(uint64_t bytes)
{
    jobj_lock_take(&jobj_g.heap_lock);
    jobj_g.reserved -= bytes < jobj_g.reserved ? bytes : jobj_g.reserved;
    jobj_lock_give(&jobj_g.heap_lock);
}

static uint32_t root_add_locked(rl_j_ref r)
{
    uint64_t v = (1ull << 32) | r;
    for (uint32_t i = 0; i < jobj_g.root_cap; i++)
        if (!jobj_g.roots[i]) {
            jobj_g.roots[i] = v;
            jobj_g.root_count++;
            return i + 1;
        }
    uint32_t cap = jobj_g.root_cap ? jobj_g.root_cap * 2 : 16;
    uint64_t *n = realloc(jobj_g.roots, cap * sizeof *n);
    if (!n)
        return 0;
    memset(n + jobj_g.root_cap, 0, (cap - jobj_g.root_cap) * sizeof *n);
    uint32_t i = jobj_g.root_cap;
    jobj_g.roots = n;
    jobj_g.root_cap = cap;
    jobj_g.roots[i] = v;
    jobj_g.root_count++;
    return i + 1;
}

uint32_t rl_j_root_add(rl_j_ref r)
{
    jobj_lock_take(&jobj_g.heap_lock);
    uint32_t h = root_add_locked(r);
    jobj_lock_give(&jobj_g.heap_lock);
    return h;
}

void rl_j_root_remove(uint32_t handle)
{
    jobj_lock_take(&jobj_g.heap_lock);
    if (handle != 0 && handle <= jobj_g.root_cap && jobj_g.roots[handle - 1]) {
        jobj_g.roots[handle - 1] = 0;
        jobj_g.root_count--;
    }
    jobj_lock_give(&jobj_g.heap_lock);
}

static uint32_t map_slot(uint32_t key, uint32_t cap) { return (key * 2654435761u) & (cap - 1); }

bool jobj_map_get(const jobj_map *m, uint32_t key, uint64_t *val)
{
    if (!m->cap)
        return false;
    for (uint32_t h = map_slot(key, m->cap);; h = (h + 1) & (m->cap - 1)) {
        if (m->keys[h] == key) {
            if (val)
                *val = m->vals[h];
            return true;
        }
        if (!m->keys[h])
            return false;
    }
}

static bool map_grow(jobj_map *m)
{
    uint32_t cap = m->cap ? m->cap * 2 : 16;
    uint32_t *keys = calloc(cap, sizeof *keys);
    uint64_t *vals = calloc(cap, sizeof *vals);
    if (!keys || !vals) {
        free(keys);
        free(vals);
        return false;
    }
    for (uint32_t i = 0; i < m->cap; i++) {
        if (!m->keys[i])
            continue;
        uint32_t h = map_slot(m->keys[i], cap);
        while (keys[h])
            h = (h + 1) & (cap - 1);
        keys[h] = m->keys[i];
        vals[h] = m->vals[i];
    }
    free(m->keys);
    free(m->vals);
    m->keys = keys;
    m->vals = vals;
    m->cap = cap;
    return true;
}

bool jobj_map_put(jobj_map *m, uint32_t key, uint64_t val)
{
    if ((m->count + 1) * 2 > m->cap && !map_grow(m))
        return false;
    uint32_t h = map_slot(key, m->cap);
    while (m->keys[h] && m->keys[h] != key)
        h = (h + 1) & (m->cap - 1);
    if (!m->keys[h])
        m->count++;
    m->keys[h] = key;
    m->vals[h] = val;
    return true;
}

void jobj_map_del(jobj_map *m, uint32_t key)
{
    if (!m->cap)
        return;
    uint32_t h = map_slot(key, m->cap);
    while (m->keys[h] != key) {
        if (!m->keys[h])
            return;
        h = (h + 1) & (m->cap - 1);
    }
    m->keys[h] = 0;
    m->count--;
    for (uint32_t i = (h + 1) & (m->cap - 1); m->keys[i]; i = (i + 1) & (m->cap - 1)) {
        uint32_t k = m->keys[i];
        uint64_t v = m->vals[i];
        m->keys[i] = 0;
        uint32_t j = map_slot(k, m->cap);
        while (m->keys[j])
            j = (j + 1) & (m->cap - 1);
        m->keys[j] = k;
        m->vals[j] = v;
    }
}

void jobj_map_filter(jobj_map *m, bool (*keep)(uint32_t key), void (*drop)(uint64_t val))
{
    uint32_t w = 0;
    for (uint32_t i = 0; i < m->cap; i++) {
        if (!m->keys[i])
            continue;
        if (keep(m->keys[i])) {
            m->keys[w] = m->keys[i];
            m->vals[w++] = m->vals[i];
        } else if (drop) {
            drop(m->vals[i]);
        }
    }
    uint32_t live = w;
    uint32_t *keys = malloc((live ? live : 1) * sizeof *keys);
    uint64_t *vals = malloc((live ? live : 1) * sizeof *vals);
    if (!keys || !vals) {
        free(keys);
        free(vals);
        for (uint32_t i = live; i < m->cap; i++)
            m->keys[i] = 0;
        m->count = 0;
        for (uint32_t i = 0; i < live; i++) {
            uint32_t k = m->keys[i];
            uint64_t v = m->vals[i];
            m->keys[i] = 0;
            jobj_map_put(m, k, v);
        }
        return;
    }
    memcpy(keys, m->keys, live * sizeof *keys);
    memcpy(vals, m->vals, live * sizeof *vals);
    memset(m->keys, 0, m->cap * sizeof *m->keys);
    m->count = 0;
    for (uint32_t i = 0; i < live; i++)
        jobj_map_put(m, keys[i], vals[i]);
    free(keys);
    free(vals);
}
