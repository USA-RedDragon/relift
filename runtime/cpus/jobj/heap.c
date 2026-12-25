/**
 * @file heap.c
 * @brief jobj's start, the heap region and its allocator (a first-fit free list over a bump region, no collector
 * yet), heap accounting, global roots and the small hash map the other files share.
 */
#include "jobj_int.h"

#include "core.h"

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
    return l->string_value != 0;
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
    rl_j_env *e = &jobj_g.main_env;
    e->priv = &jobj_g.main_priv;
    jobj_g.main_priv.handle = 1;
    jobj_g.next_handle = 2;
    jobj_g.thread_count = 1;
    jobj_cur = e;
    jobj_g.oome = jobj_alloc(e, jobj_g.lib->out_of_memory, jobj_g.lib->out_of_memory->size);
    if (!jobj_g.oome)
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
    free(jobj_g.owned);
    if (jobj_vm.base)
        rl_vm_destroy(&jobj_vm);
    jobj_cur = NULL;
    memset(&jobj_g, 0, sizeof jobj_g);
    return -1;
}

rl_j_env *rl_j_main_env(void) { return jobj_g.prog ? &jobj_g.main_env : NULL; }

rl_j_env *rl_j_current(void) { return jobj_cur; }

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
    return (c->size + JOBJ_ALIGN - 1) & ~(JOBJ_ALIGN - 1);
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
    if (size <= jobj_g.limit && jobj_g.used + jobj_g.reserved + size <= jobj_g.limit)
        r = take_block((uint32_t)size);
    if (!r) {
        if (e)
            e->exc = jobj_g.oome;
        return 0;
    }
    memset(jobj_g.base + r, 0, (size_t)size);
    jobj_set32(r, 0, cls->id);
    jobj_g.used += size;
    return r;
}

void jobj_free(rl_j_ref r)
{
    uint32_t size = jobj_object_size(r);
    jobj_g.used -= size;
    if (r + size == jobj_g.top) {
        jobj_g.top = r;
        return;
    }
    jobj_set32(r, 0, size);
    jobj_set32(r, 4, jobj_g.free_head);
    jobj_g.free_head = r;
}

uint64_t rl_j_heap_free(void) { return jobj_g.limit - jobj_g.used - jobj_g.reserved; }

uint64_t rl_j_heap_total(void) { return jobj_g.limit; }

bool rl_j_heap_reserve(rl_j_env *e, uint64_t bytes)
{
    if (bytes > rl_j_heap_free()) {
        rl_j_gc(e);
        if (bytes > rl_j_heap_free()) {
            e->exc = jobj_g.oome;
            return false;
        }
    }
    jobj_g.reserved += bytes;
    return true;
}

void rl_j_heap_release(uint64_t bytes) { jobj_g.reserved -= bytes < jobj_g.reserved ? bytes : jobj_g.reserved; }

uint32_t rl_j_root_add(rl_j_ref r)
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

void rl_j_root_remove(uint32_t handle)
{
    if (handle == 0 || handle > jobj_g.root_cap || !jobj_g.roots[handle - 1])
        return;
    jobj_g.roots[handle - 1] = 0;
    jobj_g.root_count--;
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
