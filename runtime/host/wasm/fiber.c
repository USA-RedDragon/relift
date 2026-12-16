/** @file fiber.c
 * @brief The fiber interface on WebAssembly: one guest CPU runs on the host's own stack. WebAssembly
 * cannot switch stacks, so a second CPU needs a resumable step instead and fails here at set-up.
 */
#include "fiber.h"

rl_fiber *rl_fiber_live[RL_FIBER_SLOTS];

int rl_fiber_init(rl_fiber *f, size_t stack, rl_fiber_entry *entry, void *arg)
{
    (void)f;
    (void)stack;
    (void)entry;
    (void)arg;
    return -1;
}

void rl_fiber_free(rl_fiber *f) { (void)f; }

const rl_fiber *rl_fiber_find(uintptr_t addr, bool *in_guard)
{
    (void)addr;
    if (in_guard)
        *in_guard = false;
    return NULL;
}

void rl_fiber_thread_init(void) {}

uint64_t rl_fiber_fp_mode_diff(void) { return 0; }

void rl_fiber_swap(void **save, void *load_sp)
{
    (void)save;
    (void)load_sp;
    __builtin_trap();
}

void *rl_fiber_prepare(void *top, rl_fiber_entry *entry, void *arg, const void *const *teb)
{
    (void)top;
    (void)entry;
    (void)arg;
    (void)teb;
    return NULL;
}
