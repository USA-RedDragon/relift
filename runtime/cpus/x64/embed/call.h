/* Win64 call frame in nonidentity guest storage. */
#include <relift/x64/abi.h>
#include "core/embed/instance.h"
#define CODE_SHIFT RL_X64_CODE_SHIFT
#define COOKIE UINT64_C(0xff0)
#include "core/embed/dispatch.h"

static uint64_t bits64(double x) { uint64_t v; memcpy(&v, &x, 8); return v; }
static uint64_t bits32(float x) { uint32_t v; memcpy(&v, &x, 4); return v; }

uint64_t rl_x64_ret_elsewhere(rl_ctx *c, uint64_t to, uint64_t pc)
{
    if (to != RL_PENDING || c->pend.kind == RL_PEND_NONE) {
        c->pc = pc;
        c->pend.pc = to;
        c->pend.kind = RL_PEND_REDIRECT;
    }
    return RL_PENDING;
}
int rl_x64_trap(rl_ctx *c, uint8_t *mem, uint32_t code) { return (int)embed_fault(c, GUEST); }
int rl_x64_guard_trap(rl_ctx *c, uint8_t *mem, uint32_t code, uint64_t pc) { return (int)embed_fault(c, GUEST); }
/* An instruction the lift could not translate (data in .text, a static miss): reaching it fails the call. */
int rl_undefined(rl_ctx *c, uint8_t *mem, uint64_t pc, uint64_t insn) { return (int)embed_fault(c, GUEST); }
typedef struct { const char *name; unsigned count, fp; void (*service)(rl_ctx *, uint8_t *); int vk; } embed_import;
typedef struct { const char *name; uint64_t pc; } embed_export;

static int enter(struct rl_thread *t, uint64_t pc, const uint64_t args[8], uint64_t *out)
{
    rl_ctx c = {0};
    c.thread = t;
    c.time.budget = INT64_MAX;
    c.disp_table = t->image->table;
    c.disp_count = t->image->slots;
    c.entry_set = 1;
    c.entry_ra = COOKIE;
    c.mxcsr = RL_X64_MXCSR_DEFAULT;
    c.fcw = RL_X64_FCW_DEFAULT;
    c.ftw = UINT16_MAX;
    c.if_ = 1;
    c.gs_base = t->tp;
    c.host_floor = rl_host_floor(0, RL_HOST_SP());
    uint64_t sp = c.r[4] = t->stack + STACK - 72;
    rl_st64(t->image->mem, sp, COOKIE);
    unsigned regs[] = {1, 2, 8, 9};
    for (unsigned i = 0; i < 4; ++i) {
        c.r[regs[i]] = args[i];
        c.xmm[i] = args[i];
        rl_st64(t->image->mem, sp + 40 + 8*i, args[i+4]);
    }
    int rc = execute(&c, pc);
    if (!rc)
        *out = c.r[0];
    return rc;
}