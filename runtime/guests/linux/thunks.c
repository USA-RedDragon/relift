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

#include <stdlib.h>
#include <string.h>

/** @brief Bytes of one slot. */
#define SLOT_BYTES 16

static const tg_lib *lib_at(uint32_t i) { return ((const tg_lib *const *)lx.prog->thunk_libs)[i]; }

int lx_thunks_init(void)
{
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
