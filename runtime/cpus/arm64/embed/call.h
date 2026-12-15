/* AAPCS64 embedding personality. Lifted code uses the same rl_ctx, lookup,
 * return and pending ABI as program mode. No process-side helper library. */
#include <relift/arm64/abi.h>
#include "core/embed/instance.h"

#define COOKIE UINT64_C(0xff0)

#define CODE_SHIFT RL_ARM64_CODE_SHIFT
#include "core/embed/dispatch.h"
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
    int rc = execute(&c, pc);
    if (!rc)
        *out = c.x[0];
    return rc;
}
