/** @file fiber.c
 * @brief Plain WASI has only the host stack. With RL_WASM_JSPI, the launcher
 * suspends Wasm call frames and switches the exported __stack_pointer between
 * independent linear-memory C stacks. Linear memory has no page guards.
 */
#include "fiber.h"

rl_fiber *rl_fiber_live[RL_FIBER_SLOTS];

#ifdef RL_WASM_JSPI
#include <stdlib.h>

typedef struct {
    rl_fiber_entry *entry;
    void *arg;
} start_frame;

__attribute__((import_module("relift_fiber"), import_name("swap")))
void wasm_swap(void **from, rl_fiber *to, void *top);
__attribute__((import_module("relift_fiber"), import_name("drop")))
void wasm_drop(rl_fiber *f);

__attribute__((export_name("relift_fiber_start"))) void wasm_start(rl_fiber *f)
{
    start_frame *frame = (void *)f->top;
    frame->entry(frame->arg);
    __builtin_trap();
}

int rl_fiber_init(rl_fiber *f, size_t stack, rl_fiber_entry *entry, void *arg)
{
    if (!stack)
        stack = RL_FIBER_STACK_DEFAULT;
    if (stack > SIZE_MAX - 15 - sizeof(start_frame))
        return -1;
    size_t n = stack + 15 + sizeof(start_frame);
    uint8_t *base = malloc(n);
    if (!base)
        return -1;
    uint8_t *top = (uint8_t *)((uintptr_t)(base + stack + 15) & ~(uintptr_t)15);
    start_frame *frame = (void *)top;
    *frame = (start_frame){entry, arg};
    *f = (rl_fiber){.sp = f, .first_sp = f, .alloc = base, .alloc_len = n, .limit = base, .top = top};
    return 0;
}

void rl_fiber_free(rl_fiber *f)
{
    wasm_drop(f);
    free(f->alloc);
}

void rl_fiber_swap(void **save, void *load_sp)
{
    /* sp is the first field, so its address also identifies the home fiber. */
    rl_fiber *to = load_sp;
    *save = save;
    wasm_swap(save, to, to->top);
}
#else
int rl_fiber_init(rl_fiber *f, size_t stack, rl_fiber_entry *entry, void *arg)
{
    (void)f;
    (void)stack;
    (void)entry;
    (void)arg;
    return -1;
}

void rl_fiber_free(rl_fiber *f) { (void)f; }

void rl_fiber_swap(void **save, void *load_sp)
{
    (void)save;
    (void)load_sp;
    __builtin_trap();
}
#endif

const rl_fiber *rl_fiber_find(uintptr_t addr, bool *in_guard)
{
    (void)addr;
    if (in_guard)
        *in_guard = false;
    return NULL;
}

void rl_fiber_thread_init(void) {}

uint64_t rl_fiber_fp_mode_diff(void) { return 0; }

void *rl_fiber_prepare(void *top, rl_fiber_entry *entry, void *arg, const void *const *teb)
{
    (void)top;
    (void)entry;
    (void)arg;
    (void)teb;
    return NULL;
}
