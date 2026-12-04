/**
 * @file thunks64.c
 * @brief The guest layer's side of the 64-bit GPU-API thunks
 * (runtime/gpuapi/lp64/tg64.h): the guest heap, thunk slots and symbol
 * lookup the thunks call.
 */
#include "linux_priv.h"

#include "../../gpuapi/lp64/tg64.h"

uint64_t tg64_guest_alloc(size_t n) { return lx_heap_alloc(n); }

void tg64_guest_free(uint64_t g, size_t n) { lx_heap_free(g, n); }

uint64_t tg64_guest_slot(rl_fn fn) { return lx_thunk_slot(fn); }

uint64_t tg64_guest_symbol(const char *soname, const char *name) { return lx_thunk_symbol(soname, name); }
