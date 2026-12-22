/**
 * @file thunks.c
 * @brief Wrapped host libraries: each function of a wrapped library (the
 * generated tg_lib tables of relift-thunkgen, thunks/tg.h) gets one 16-byte
 * slot in the program's thunk window, registered in the dispatch table so a
 * guest call or jump to the slot runs the host thunk. Slots are numbered in
 * library order, then function order, so the addresses depend on the tables
 * only.
 */
#include "linux_priv.h"
#ifdef RL_LINUX_I386_GPU_THUNKS
#include "../../gpuapi/i386/tg.h"
#else
#include "thunks/tg.h"
#endif

#include <pthread.h>
#include <stdlib.h>
#include <string.h>

static void heap_reset(void);

/** @brief Bytes of one slot. */
#define SLOT_BYTES 16

static const rl_linux_program *bound;

static const rl_linux_program *bound_program(void)
{
    const rl_linux_program *binding = __atomic_load_n(&bound, __ATOMIC_ACQUIRE);
    rl_startup_read_barrier();
    return binding;
}
static const tg_lib *lib_at(const rl_linux_program *p, uint32_t i) { return ((const tg_lib *const *)p->thunk_libs)[i]; }

/** @brief The slots handed out so far: the wrapped functions', then the ones tg_guest_slot gave. */
static uint32_t slots_used;
static rl_fn dynamic_fn[256];
static uint64_t dynamic_at[256];
static unsigned dynamic_n;
static pthread_mutex_t slot_lock = PTHREAD_MUTEX_INITIALIZER;

/** @brief The guest address of symbol name of library soname in the program's symbol table, or 0. */
static uint64_t sym_lookup(const rl_linux_program *p, const char *soname, const char *name)
{
    if (!p)
        return 0;
    for (uint32_t i = 0; i < p->sym_count; i++)
        if (strcmp(p->syms[i].soname, soname) == 0 && strcmp(p->syms[i].name, name) == 0)
            return p->syms[i].addr;
    return 0;
}

static void publish_thunks(void *data)
{
    const rl_linux_program *p = lx.prog;
    uint32_t n = *(uint32_t *)data;
    heap_reset();
    slots_used = n;
    dynamic_n = 0;
#ifndef RL_LINUX_I386_GPU_THUNKS
    if (n)
        for (uint32_t i = 0; i < p->thunk_lib_count; i++) {
            const tg_lib *l = lib_at(p, i);
            for (uint32_t d = 0; d < l->data_count; d++)
                l->data[d].at = (uint32_t)sym_lookup(p, l->soname, l->data[d].name);
        }
#endif
    __atomic_store_n(&bound, p, __ATOMIC_RELEASE);
}

void lx_bind_thunks(void)
{
    const rl_linux_program *p = bound_program();
    if (slots_used)
        for (uint32_t i = 0; i < p->thunk_lib_count; i++) {
            const tg_lib *l = lib_at(p, i);
            if (l->bind)
                l->bind();
        }
}

int lx_register_units(rl_startup *tx, uint32_t *slots)
{
    const rl_linux_program *p = lx.prog;
    uint64_t n = 0;
    for (uint32_t i = 0; i < p->thunk_lib_count; i++)
        n += lib_at(p, i)->count;
    if (n > p->thunk_slots || (n && (p->thunk_base < p->code_lo || p->thunk_base >= p->code_hi ||
                                    SLOT_BYTES * (n - 1) >= p->code_hi - p->thunk_base)))
        return -1;
    if (rl_startup_flat(tx, p->code_lo, p->code_hi, NULL, 0, p->image_id) != 0)
        return -1;
    *slots = 0;
    for (uint32_t i = 0; n && i < p->thunk_lib_count; i++) {
        const tg_lib *l = lib_at(p, i);
#ifndef RL_LINUX_I386_GPU_THUNKS
        for (uint32_t d = 0; d < l->data_count; d++)
            if (!sym_lookup(p, l->soname, l->data[d].name))
                return -1;
#endif
        for (uint32_t j = 0; j < l->count; j++, (*slots)++)
            if (rl_startup_set(tx, p->thunk_base + (uint64_t)SLOT_BYTES * *slots, l->fns[j].thunk) != 0)
                return -1;
    }
    if (rl_startup_units(tx, p->units, p->unit_count) != 0)
        return -1;
    return rl_startup_defer(tx, publish_thunks, NULL, slots);
}

uint64_t lx_thunk_slot(rl_fn fn)
{
    const rl_linux_program *p = bound_program();
    if (!p)
        return 0;
    uint64_t at = 0;
    pthread_mutex_lock(&slot_lock);
    for (unsigned i = 0; i < dynamic_n; i++)
        if (dynamic_fn[i] == fn)
            at = dynamic_at[i];
    if (!at && dynamic_n < 256 && slots_used < p->thunk_slots) {
        uint64_t a = p->thunk_base + (uint64_t)SLOT_BYTES * slots_used;
        if (rl_dispatch_set(a, fn) == 0) {
            slots_used++;
            dynamic_fn[dynamic_n] = fn;
            dynamic_at[dynamic_n++] = a;
            at = a;
        }
    }
    pthread_mutex_unlock(&slot_lock);
    return at;
}

uint32_t tg_guest_slot(rl_fn fn) { return (uint32_t)lx_thunk_slot(fn); }

uint64_t lx_thunk_symbol(const char *soname, const char *name)
{
    uint64_t a = lx_thunk_lookup(soname, name);
    return a ? a : sym_lookup(bound_program(), soname, name);
}

uint32_t tg_guest_symbol(const char *soname, const char *name) { return (uint32_t)lx_thunk_symbol(soname, name); }

int tg_guest_errno(int e) { return lx_errno(e); }

static int by_name(const void *key, const void *elem) { return strcmp(key, ((const tg_fn *)elem)->name); }

uint64_t lx_thunk_lookup(const char *soname, const char *name)
{
    const rl_linux_program *p = bound_program();
    if (!p)
        return 0;
    uint64_t first = 0;
    for (uint32_t i = 0; i < p->thunk_lib_count; i++) {
        const tg_lib *l = lib_at(p, i);
        if (strcmp(l->soname, soname) == 0) {
            const tg_fn *f = bsearch(name, l->fns, l->count, sizeof *l->fns, by_name);
            return f ? p->thunk_base + (uint64_t)SLOT_BYTES * (first + (uint64_t)(f - l->fns)) : 0;
        }
        first += l->count;
    }
    return 0;
}

bool lx_program_draws(const rl_linux_program *p)
{
    static const char *const gpu[] = {"libGL.so.1", "libEGL.so.1", "libvulkan.so.1"};
    for (uint32_t i = 0; p && p->thunk_libs && i < p->thunk_lib_count; i++) {
        const char *s = ((const tg_lib *const *)p->thunk_libs)[i]->soname;
        for (unsigned g = 0; g < sizeof gpu / sizeof gpu[0]; g++)
            if (strcmp(s, gpu[g]) == 0)
                return true;
    }
    return false;
}

bool lx_thunk_lib_wrapped(const char *soname)
{
    const rl_linux_program *p = bound_program();
    for (uint32_t i = 0; p && i < p->thunk_lib_count; i++)
        if (strcmp(lib_at(p, i)->soname, soname) == 0)
            return true;
    return false;
}

/**
 * @brief The guest heap the thunks use for structures, strings and shadows
 * (tg.h's tg_guest_alloc): requests below half a page come from pages cut
 * into blocks of a power-of-two size (16 to 2048 bytes), kept on a free list
 * per size, and larger ones are whole pages from lx_guest_alloc. Blocks are
 * zeroed when handed out and 16-byte aligned.
 */
enum { MIN_SHIFT = 4, MAX_SHIFT = 11, CLASSES = MAX_SHIFT - MIN_SHIFT + 1 };

static pthread_mutex_t heap_lock = PTHREAD_MUTEX_INITIALIZER;
static uint64_t free_list[CLASSES];

/** @brief The size class of n bytes (n at most 2048). */
static unsigned class_of(size_t n)
{
    unsigned c = 0;
    while (((size_t)16 << c) < n)
        c++;
    return c;
}

uint64_t lx_heap_alloc(size_t n)
{
    if (n == 0)
        n = 1;
    if (n > ((size_t)1 << MAX_SHIFT))
        return lx_guest_alloc(n);
    unsigned c = class_of(n);
    size_t size = (size_t)16 << c;
    pthread_mutex_lock(&heap_lock);
    if (!free_list[c]) {
        uint64_t page = lx_guest_alloc(L_PAGE);
        if (!page) {
            pthread_mutex_unlock(&heap_lock);
            return 0;
        }
        for (size_t off = L_PAGE; off >= size; off -= size) {
            uint64_t at = page + off - size;
            memcpy(rl_mem_base() + at, &free_list[c], 8);
            free_list[c] = at;
        }
    }
    uint64_t at = free_list[c];
    memcpy(&free_list[c], rl_mem_base() + at, 8);
    pthread_mutex_unlock(&heap_lock);
    memset(rl_mem_base() + at, 0, size);
    return at;
}

void lx_heap_free(uint64_t g, size_t n)
{
    if (!g)
        return;
    if (n == 0)
        n = 1;
    if (n > ((size_t)1 << MAX_SHIFT)) {
        lx_guest_free(g, n);
        return;
    }
    unsigned c = class_of(n);
    pthread_mutex_lock(&heap_lock);
    memcpy(rl_mem_base() + g, &free_list[c], 8);
    free_list[c] = g;
    pthread_mutex_unlock(&heap_lock);
}

uint32_t tg_guest_alloc(size_t n) { return (uint32_t)lx_heap_alloc(n); }

void tg_guest_free(uint32_t g, size_t n) { lx_heap_free(g, n); }

uint32_t tg_guest_range(size_t n)
{
    if (n == 0 || n > 0x7fffffffu)
        return 0;
    return (uint32_t)lx_guest_alloc(n);
}

void tg_guest_range_free(uint32_t g, size_t n)
{
    if (g)
        lx_guest_free(g, n);
}

uint8_t *tg_mem_base(void) { return rl_mem_base(); }

/** @brief Forgets every block: a new guest address space starts with an empty heap. */
static void heap_reset(void)
{
    pthread_mutex_lock(&heap_lock);
    memset(free_list, 0, sizeof free_list);
    pthread_mutex_unlock(&heap_lock);
}
