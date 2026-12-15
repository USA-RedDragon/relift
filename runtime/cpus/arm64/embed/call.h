/* AAPCS64 embedding personality. Lifted code uses the same rl_ctx, lookup,
 * return and pending ABI as program mode. No process-side helper library. */
#include <relift/arm64/abi.h>
#include "core/embed/instance.h"

#define COOKIE UINT64_C(0xff0)

uint64_t embed_fault(rl_ctx *c, int status)
{
    c->pend.kind = RL_PEND_EXIT_THREAD;
    c->pend.code = status;
    return RL_PENDING;
}

int embed_access(rl_ctx *c, uint64_t a, size_t size, int write, size_t align)
{
    struct rl_thread *t = c->thread;
    if (!(a & (align - 1))) {
        if (contains(t->stack, t->stack + STACK, a, size) || contains(t->scratch, t->scratch + t->length, a, size) ||
            contains(t->tp, t->tp + t->tls_size, a, size))
            return 1;
        for (size_t i = 0; i < t->image->count; ++i) {
            const embed_segment *s = &t->image->regions[i];
            if ((!write || s->writable) && contains(s->lo, s->hi, a, size))
                return 1;
        }
    }
    embed_fault(c, MEMORY);
    return 0;
}

uint64_t rl_dispatch_miss(rl_ctx *c, uint8_t *mem) { return embed_fault(c, GUEST); }
uint64_t rl_dispatch_jump_miss(rl_ctx *c, uint8_t *mem)
{
    return c->pc == COOKIE ? COOKIE : embed_fault(c, GUEST);
}
uint64_t rl_arm64_preempt_resume(rl_ctx *c, uint8_t *mem) { return embed_fault(c, GUEST); }
int rl_svc(rl_ctx *c, uint8_t *mem, uint32_t imm) { return (int)embed_fault(c, GUEST); }
int rl_brk(rl_ctx *c, uint8_t *mem, uint32_t imm) { return (int)embed_fault(c, GUEST); }
void rl_sp_left(rl_ctx *c, uint64_t sp) { embed_fault(c, MEMORY); }

static uint64_t gate(rl_ctx *c, uint8_t *mem)
{
    embed_image *im = c->thread->image;
    uint64_t value = 0;
    embed_callback cb = im->callbacks[(c->pc - GATE_BASE) >> RL_ARM64_CODE_SHIFT];
    embed_host guest = save_host();
    restore_host(&c->thread->caller);
    int rc = cb(im->user, c->x[0], &value);
    restore_host(&guest);
    if (rc)
        return embed_fault(c, IMPORT);
    c->x[0] = value;
    return c->x[30];
}

static int enter(struct rl_thread *t, uint64_t pc, const uint64_t args[8], uint64_t *out)
{
    rl_ctx c = {0};
    c.thread = t;
    c.tpidr_el0 = t->tp;
    c.sp = t->stack + STACK;
    c.stack_lo = t->stack;
    c.stack_hi = c.sp;
    c.time.budget = INT64_MAX;
    c.disp_table = t->image->table;
    c.disp_count = t->image->slots;
    c.entry_ra = c.x[30] = COOKIE;
    c.entry_set = 1;
    memcpy(c.x, args, 8 * sizeof(uint64_t));
    while (pc != COOKIE) {
        c.pc = pc;
        pc = rl_lookup(&c, pc)(&c, t->image->mem);
        if (c.pend.kind == RL_PEND_REDIRECT) {
            pc = c.pend.pc;
            c.pend.kind = RL_PEND_NONE;
        } else if (c.pend.kind == RL_PEND_RETURN) {
            break;
        } else if (c.pend.kind != RL_PEND_NONE || pc == RL_PENDING) {
            return c.pend.kind == RL_PEND_EXIT_THREAD ? (int)c.pend.code : GUEST;
        }
    }
    *out = c.x[0];
    return SUCCESS;
}
