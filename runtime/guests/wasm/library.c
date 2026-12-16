/** @file library.c
 * @brief Library mode: a lifted module as a WASI reactor. The module is instantiated once, by _initialize, in
 * a stable reservation of this module's linear memory; the gates (gates.c, from relift-wasm) call its
 * exports. The library's memory is that reservation: a guest address is an offset from relift_memory_base().
 * JavaScript or another module reads and writes it there, after asking the library's own allocator (an export)
 * for space, and relift_memory_check validates every pointer and length pair before use.
 */
#include <wasm.h>
#include <stdint.h>
#include <stdio.h>

extern const rl_wasm_module library_module;
static rl_ctx *ctx;
static uint8_t *memory;
static int ready;

/** The reservation is bounded to 64 MiB on this 32-bit host, like the command host. */
enum { LIMIT_PAGES = 1024 };

static int up(void)
{
    if (ready)
        return ready > 0 ? 0 : -1;
    const rl_wasm_module *m = &library_module;
    uint64_t limit = m->mem_max < LIMIT_PAGES ? m->mem_max : LIMIT_PAGES;
    ctx = m->has_memory ? rl_wasm_new_import(m, m->mem_min, limit, &memory) : rl_wasm_new(m, &memory);
    int trap = ctx ? rl_wasm_instantiate(ctx, memory) : -1;
    if (trap) {
        fprintf(stderr, "relift library: cannot start (%s)\n", ctx ? rl_wasm_trap_message(trap) : "no memory");
        ready = -1;
        return -1;
    }
    ready = 1;
    return 0;
}

__attribute__((constructor)) static void initialize(void) { up(); }

int relift_lib_call(int64_t *index, const char *name, const uint64_t *args, uint64_t *results)
{
    if (up())
        return -1;
    if (*index == -2)
        *index = rl_wasm_export_index(&library_module, name, RL_WASM_FUNC);
    if (*index < 0)
        return -1;
    int trap = rl_wasm_call(ctx, memory, (uint32_t)*index, args, results);
    if (trap)
        fprintf(stderr, "relift library: %s trapped: %s\n", name, rl_wasm_trap_message(trap));
    return trap;
}

__attribute__((export_name("relift_memory_base"))) uint32_t relift_memory_base(void)
{
    return up() ? 0 : (uint32_t)(uintptr_t)memory;
}

__attribute__((export_name("relift_memory_size"))) uint32_t relift_memory_size(void)
{
    return up() ? 0 : (uint32_t)ctx->mem_size;
}

/** The address in this module's memory of len bytes at guest address at, or 0 when they are not all inside. */
__attribute__((export_name("relift_memory_check"))) uint32_t relift_memory_check(uint32_t at, uint32_t len)
{
    if (up() || (uint64_t)at + len > ctx->mem_size)
        return 0;
    return (uint32_t)(uintptr_t)memory + at;
}
