/**
 * @file mock_x86.c
 * @brief The stand-in x86 CPU layer for the i386 Linux tests (mock_x86.h).
 */
#include "mock_x86.h"

#include <stddef.h>
#include <string.h>

/** @brief The mock CPU's context. */
struct rl_ctx {
    /** @brief The integer state. */
    rl_x86_regs regs;
    /** @brief The FXSAVE image. */
    uint8_t fx[512];
    /** @brief The core's block. */
    rl_ctx_common k;
};

static mock_guest_fn *guest_fn;

static const rl_cpu_desc mock_cpu = {
    .name = "mock-x86",
    .ctx_size = sizeof(struct rl_ctx),
    .ctx_align = 16,
    .common_offset = offsetof(struct rl_ctx, k),
    .code_shift = 0,
};

const rl_cpu_desc *rl_x86_cpu(void) { return &mock_cpu; }

void rl_x86_regs_get(const rl_ctx *c, rl_x86_regs *r) { *r = c->regs; }

void rl_x86_regs_set(rl_ctx *c, const rl_x86_regs *r) { c->regs = *r; }

void rl_x86_fx_get(const rl_ctx *c, uint8_t fx[512]) { memcpy(fx, c->fx, 512); }

void rl_x86_fx_set(rl_ctx *c, const uint8_t fx[512]) { memcpy(c->fx, fx, 512); }

void rl_x86_set_safepoint_hook(int (*hook)(rl_ctx *c, uint8_t *mem)) { (void)hook; }

void rl_x86_set_trampoline(int on) { (void)on; }

bool rl_x86_trampoline(void) { return true; }

int rl_x86_call_guest(rl_ctx *c, uint8_t *mem, uint32_t entry)
{
    if (guest_fn)
        guest_fn(c, mem, entry);
    rl_ctx_common *k = rl_common(c);
    if (k->pend.kind == RL_PEND_RETURN) {
        k->pend.kind = 0;
        return RL_OK;
    }
    return k->pend.kind ? RL_PENDING : RL_OK;
}

void mock_set_guest(mock_guest_fn *fn) { guest_fn = fn; }

rl_x86_regs *mock_regs(rl_ctx *c) { return &c->regs; }
