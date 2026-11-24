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
#include "thunks/tg.h"

#include <pthread.h>
#include <stdlib.h>
#include <string.h>

static void heap_reset(void);

/** @brief Bytes of one slot. */
#define SLOT_BYTES 16

static const tg_lib *lib_at(uint32_t i) { return ((const tg_lib *const *)lx.prog->thunk_libs)[i]; }

int lx_thunks_init(void)
{
    heap_reset();
    const rl_linux_program *p = lx.prog;
    uint32_t n = 0;
    for (uint32_t i = 0; i < p->thunk_lib_count; i++)
        n += lib_at(i)->count;
    if (n == 0)
        return 0;
    if (n > p->thunk_slots)
        return -1;
    n = 0;
    for (uint32_t i = 0; i < p->thunk_lib_count; i++) {
        const tg_lib *l = lib_at(i);
        for (uint32_t j = 0; j < l->count; j++)
            if (rl_dispatch_set(p->thunk_base + (uint64_t)SLOT_BYTES * n++, l->fns[j].thunk) != 0)
                return -1;
    }
    return 0;
}

static int by_name(const void *key, const void *elem) { return strcmp(key, ((const tg_fn *)elem)->name); }

uint64_t lx_thunk_lookup(const char *soname, const char *name)
{
    const rl_linux_program *p = lx.prog;
    uint64_t first = 0;
    for (uint32_t i = 0; i < p->thunk_lib_count; i++) {
        const tg_lib *l = lib_at(i);
        if (strcmp(l->soname, soname) == 0) {
            const tg_fn *f = bsearch(name, l->fns, l->count, sizeof *l->fns, by_name);
            return f ? p->thunk_base + (uint64_t)SLOT_BYTES * (first + (uint64_t)(f - l->fns)) : 0;
        }
        first += l->count;
    }
    return 0;
}

bool lx_thunk_lib_wrapped(const char *soname)
{
    for (uint32_t i = 0; i < lx.prog->thunk_lib_count; i++)
        if (strcmp(lib_at(i)->soname, soname) == 0)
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
static uint32_t free_list[CLASSES];

/** @brief The size class of n bytes (n at most 2048). */
static unsigned class_of(size_t n)
{
    unsigned c = 0;
    while (((size_t)16 << c) < n)
        c++;
    return c;
}

uint32_t tg_guest_alloc(size_t n)
{
    if (n == 0)
        n = 1;
    if (n > ((size_t)1 << MAX_SHIFT)) {
        uint64_t a = lx_guest_alloc(n);
        return (uint32_t)a;
    }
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
            uint32_t at = (uint32_t)(page + off - size);
            memcpy(rl_mem_base() + at, &free_list[c], 4);
            free_list[c] = at;
        }
    }
    uint32_t at = free_list[c];
    memcpy(&free_list[c], rl_mem_base() + at, 4);
    pthread_mutex_unlock(&heap_lock);
    memset(rl_mem_base() + at, 0, size);
    return at;
}

void tg_guest_free(uint32_t g, size_t n)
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
    memcpy(rl_mem_base() + g, &free_list[c], 4);
    free_list[c] = g;
    pthread_mutex_unlock(&heap_lock);
}

uint8_t *tg_mem_base(void) { return rl_mem_base(); }

/** @brief Forgets every block: a new guest address space starts with an empty heap. */
static void heap_reset(void)
{
    pthread_mutex_lock(&heap_lock);
    memset(free_list, 0, sizeof free_list);
    pthread_mutex_unlock(&heap_lock);
}
