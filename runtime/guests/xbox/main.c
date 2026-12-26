/**
 * @file main.c
 * @brief A built title's start (rl_xbox_main): the machine, the dispatch table
 * of the title's lifted code and the kernel stubs, the image and its bound
 * thunks, the first thread's stack, TLS and KPCR, and the call of the entry.
 * The title runs until HalReturnToFirmware or a stop report; an entry that
 * returns (nxdk's starts main on a thread of its own) ends only its thread.
 */
#include "xbox_int.h"

#include <relift/finish.h>

#include <stdio.h>
#include <string.h>

/** @brief The stack a title gets when its header asks for less. */
#define XB_MAIN_STACK 0x00010000u

static uint32_t page_up(uint32_t n) { return (n + XB_PAGE - 1u) & ~(XB_PAGE - 1u); }

/** @brief The first thread's stack and TLS block: its lowest address in *base, the stack top in *top, the TLS data in *tls (0 when the title has none). */
static bool thread_memory(rl_xbox *m, const rl_xbox_program *p, uint32_t *base, uint32_t *top, uint32_t *tls)
{
    uint8_t *mem = m->vm.base;
    uint32_t stack = page_up(p->stack_size < XB_MAIN_STACK ? XB_MAIN_STACK : p->stack_size);
    uint32_t raw = p->tls_end > p->tls_start ? p->tls_end - p->tls_start : 0;
    uint32_t tls_bytes = p->tls_start || p->tls_zero ? (raw + p->tls_zero + 4u + 15u) & ~15u : 0;
    int64_t pg = xb_pages_alloc(m, (stack + page_up(tls_bytes)) / XB_PAGE, 0, XB_PAGES - 1u, 1, true, XB_PG_SYSTEM);
    if (pg < 0)
        return false;
    *base = RL_XBOX_RAM_MIRROR + (uint32_t)pg * XB_PAGE;
    *top = *base + stack;
    *tls = 0;
    if (tls_bytes) {
        uint32_t at = *top + 4u;
        for (uint32_t i = 0; i < raw; i++)
            rl_st8(mem, at + i, rl_ld8(mem, p->tls_start + i));
        rl_st32(mem, *top, at);
        *tls = at;
        if (p->tls_index)
            rl_st32(mem, p->tls_index, 0);
    }
    return true;
}

static int run(const rl_xbox_program *p)
{
    if (rl_core_init(rl_xbox_guest(), rl_x86_cpu()) != 0) {
        rl_stop("xbox", "the runtime did not start");
    }
    const rl_unit *units[] = {p->unit, rl_xbox_kernel_unit()};
    if (rl_units_register_flat(RL_XBOX_KSTUBS, p->code_hi > p->base + p->size ? p->code_hi : p->base + p->size, units, 2,
                               NULL) != 0) {
        rl_stop("xbox", "the title's code did not register");
    }
    rl_xbox *m = rl_xbox_create();
    if (!m) {
        rl_stop("xbox", "no host memory for the 4 GiB guest space");
    }
    uint8_t *mem = rl_xbox_mem(m);
    if (!rl_xbox_load_image(m, p->base, p->image, p->size)) {
        rl_stop("xbox", "the image at 0x%08x (%u bytes) is not in RAM", p->base, p->size);
    }
    if (rl_xbox_bind_thunks(m, p->thunks) < 0) {
        rl_stop("xbox", "%s", rl_xbox_last_stop(m));
    }
    struct rl_thread *t = rl_thread_alloc();
    if (!t) {
        rl_stop("xbox", "no host memory for the first thread");
    }
    rl_thread_bind(t);
    rl_ctx *c = t->ctx;
    c->time.budget = INT64_MAX / 2;
    uint32_t base, top, tls;
    if (!thread_memory(m, p, &base, &top, &tls) || !xb_main_thread(m, top, base, tls)) {
        rl_stop("xbox", "no guest memory for the first thread");
    }
    c->r[4] = top - 4u;
    rl_st32(mem, c->r[4], RL_X86_CALL_SENTINEL);
    int rc = rl_x86_call_guest(c, mem, p->entry);
    if (rc == RL_OK) {
        xb_first_thread_returned(m);
        return 0;
    }
    if (c->pend.kind == RL_PEND_EXIT_PROCESS)
        return (int)c->pend.code;
    return (int)rl_stop_code(c, "xbox", "the title stopped (pending %d at eip 0x%08x)", (int)c->pend.kind, c->pc);
}

int rl_xbox_main(const rl_xbox_program *p, int argc, char **argv)
{
    for (int i = 1; i < argc; i++) {
        fprintf(stderr, "xbox: unknown option %s (no options yet)\n", argv[i]);
        return 2;
    }
    return run(p);
}
