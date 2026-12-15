/**
 * @file wasm.c
 * @brief The WebAssembly CPU layer: linear memory reserved once at its
 * largest size so its base never moves, growth by page protection, the value
 * stack, tables, traps, instantiation and calls into lifted functions.
 */
#include "wasm.h"

#include <string.h>

#include <stdio.h>
#include <stdlib.h>

#if defined(_WIN32)
#include <windows.h>
static void *reserve(uint64_t n) { return VirtualAlloc(NULL, (SIZE_T)n, MEM_RESERVE, PAGE_NOACCESS); }
static int commit(uint8_t *p, uint64_t n) { return VirtualAlloc(p, (SIZE_T)n, MEM_COMMIT, PAGE_READWRITE) ? 0 : -1; }
#else
#include <sys/mman.h>
static void *reserve(uint64_t n)
{
    void *p = mmap(NULL, (size_t)n, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    return p == MAP_FAILED ? NULL : p;
}
static int commit(uint8_t *p, uint64_t n) { return mprotect(p, (size_t)n, PROT_READ | PROT_WRITE); }
#endif

#define PAGE (UINT64_C(65536))

RL_TEXT_BOUNDS_DEFINE()

int rl_wasm_trap(rl_ctx *c, uint8_t *mem, uint32_t code, uint64_t pc)
{
    (void)mem;
    if (!c->trap) {
        c->trap = code;
        c->trap_pc = pc;
    }
    return RL_PENDING;
}

uint32_t rl_wasm_grow(rl_ctx *c, uint8_t *mem, uint64_t size, uint32_t delta)
{
    uint64_t old = size / PAGE;
    uint64_t want = old + delta;
    if (want * PAGE > c->mem_max)
        return UINT32_MAX;
    if (delta && commit(mem + size, (uint64_t)delta * PAGE) != 0)
        return UINT32_MAX;
    c->mem_size = want * PAGE;
    return (uint32_t)old;
}

uint64_t rl_dispatch_miss(rl_ctx *c, uint8_t *mem) { return (uint64_t)rl_wasm_trap(c, mem, RL_WASM_TRAP_UNSUPPORTED, c->pc); }

uint64_t rl_dispatch_jump_miss(rl_ctx *c, uint8_t *mem) { return rl_dispatch_miss(c, mem); }

int rl_undefined(rl_ctx *c, uint8_t *mem, uint64_t pc, uint32_t insn)
{
    (void)insn;
    return rl_wasm_trap(c, mem, RL_WASM_TRAP_UNSUPPORTED, pc);
}

const char *rl_wasm_trap_message(uint32_t code)
{
    switch (code) {
    case RL_WASM_TRAP_UNREACHABLE: return "unreachable";
    case RL_WASM_TRAP_MEMORY: return "out of bounds memory access";
    case RL_WASM_TRAP_DIV_ZERO: return "integer divide by zero";
    case RL_WASM_TRAP_INT_OVERFLOW: return "integer overflow";
    case RL_WASM_TRAP_INVALID_CONV: return "invalid conversion to integer";
    case RL_WASM_TRAP_UNDEFINED_ELEMENT: return "undefined element";
    case RL_WASM_TRAP_UNINITIALIZED_ELEMENT: return "uninitialized element";
    case RL_WASM_TRAP_SIGNATURE: return "indirect call type mismatch";
    case RL_WASM_TRAP_STACK: return "call stack exhausted";
    case RL_WASM_TRAP_TABLE: return "out of bounds table access";
    case RL_WASM_TRAP_UNSUPPORTED: return "unsupported instruction";
    case RL_WASM_TRAP_EXIT: return "exit";
    default: return "trap";
    }
}

rl_ctx *rl_wasm_new(const rl_wasm_module *m, uint8_t **mem)
{
    rl_ctx *c = calloc(1, sizeof *c);
    if (!c)
        return NULL;
    c->mod = m;
    uint64_t max = m->has_memory ? m->mem_max * PAGE : 0;
    uint64_t size = max + PAGE;
    uint8_t *base = reserve(size);
    if (!base)
        return NULL;
    c->mem_max = max;
    c->mem_size = 0;
    if (m->has_memory && m->mem_min && rl_wasm_grow(c, base, 0, (uint32_t)m->mem_min) == UINT32_MAX)
        return NULL;
    *mem = base;
    c->g = calloc(m->nglobals ? m->nglobals : 1, sizeof(uint64_t));
    c->tables = calloc(m->ntables ? m->ntables : 1, sizeof(rl_wasm_table));
    for (uint32_t i = 0; i < m->ntables; i++) {
        c->tables[i].size = m->table_lim[i][0];
        c->tables[i].max = m->table_lim[i][1];
        c->tables[i].e = calloc(c->tables[i].size ? c->tables[i].size : 1, sizeof(rl_wasm_elem));
    }
    uint64_t *stack = calloc((size_t)RL_WASM_STACK_SLOTS, sizeof(uint64_t));
    if (!c->g || !c->tables || !stack)
        return NULL;
    c->fp = stack;
    c->fp_hi = stack + RL_WASM_STACK_SLOTS;
    c->depth_max = RL_WASM_DEPTH_MAX;
    return c;
}

void rl_wasm_set_elem(rl_ctx *c, rl_wasm_table *tb, uint64_t i, uint64_t v)
{
    rl_wasm_elem *e = &tb->e[i];
    if (!v) {
        e->fn = 0;
        return;
    }
    uint32_t f = (uint32_t)(v - 1);
    e->fn = c->mod->funcs[f];
    e->type = c->mod->func_type[f];
    e->frame = c->mod->func_frame[f];
}

int rl_wasm_call(rl_ctx *c, uint8_t *mem, uint32_t func, const uint64_t *args, uint64_t *results)
{
    const rl_wasm_module *m = c->mod;
    uint32_t np = m->func_arity[func][0], nr = m->func_arity[func][1];
    uint64_t *fp = c->fp;
    for (uint32_t i = 0; i < np; i++)
        fp[i] = args[i];
    c->trap = 0;
    c->depth = 1;
    uint64_t rc = m->funcs[func](c, mem);
    c->fp = fp;
    c->depth = 0;
    if (rc != RL_OK)
        return c->trap ? (int)c->trap : RL_WASM_TRAP_UNSUPPORTED;
    for (uint32_t i = 0; i < nr; i++)
        results[i] = fp[i];
    return 0;
}

int rl_wasm_instantiate(rl_ctx *c, uint8_t *mem)
{
    c->trap = 0;
    if (c->mod->instantiate(c, mem) != RL_OK)
        return c->trap ? (int)c->trap : RL_WASM_TRAP_UNSUPPORTED;
    if (c->mod->start >= 0)
        return rl_wasm_call(c, mem, (uint32_t)c->mod->start, NULL, NULL);
    return 0;
}

int64_t rl_wasm_export_index(const rl_wasm_module *m, const char *name, uint32_t kind)
{
    for (uint32_t i = 0; i < m->nexports; i++)
        if (m->exports[i].kind == kind && strcmp(m->exports[i].name, name) == 0)
            return m->exports[i].index;
    return -1;
}
