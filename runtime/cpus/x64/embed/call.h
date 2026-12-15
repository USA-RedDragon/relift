/* SysV or Win64 call frame in nonidentity guest storage. */
#include <relift/x64/abi.h>
#include <time.h>
#ifndef EMBED_SYSV
#define EMBED_WIN64 1
#endif
#include "core/embed/instance.h"
#define CODE_SHIFT RL_X64_CODE_SHIFT
#define COOKIE UINT64_C(0xff0)
#include "core/embed/dispatch.h"

/* Embedded calls have no process scheduler to resume them. */
uint64_t rl_x64_preempt_resume(rl_ctx *c, uint8_t *mem) { return embed_fault(c, GUEST); }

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
int rl_undefined(rl_ctx *c, uint8_t *mem, uint64_t pc, uint64_t insn)
{
    c->pc = pc;
    return (int)embed_fault(c, GUEST);
}
typedef struct { const char *name; unsigned count, fp; void (*service)(rl_ctx *, uint8_t *); int vk; } embed_import;
typedef struct { const char *name; uint64_t pc; } embed_export;

#ifdef EMBED_SYSV
static const char *embed_gate_name(uint64_t pc);
static void embed_reject(rl_ctx *c, uint8_t *mem)
{
    embed_fault(c, IMPORT);
}

static void embed_tls_addr(rl_ctx *c, uint8_t *mem)
{
    uint64_t pair = c->r[7];
    if (!embed_access(c, pair, 16, 0, 1))
        return;
    uint64_t offset = rl_ld64(mem, pair + 8);
    if (rl_ld64(mem, pair) != 1 || offset >= c->thread->tls_size) {
        embed_fault(c, MEMORY);
        return;
    }
    c->r[0] = c->thread->tp + offset;
}
#endif

static int enter(struct rl_thread *t, uint64_t pc, const uint64_t *args, uint64_t *out)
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
    c.host_floor = rl_host_floor(0, RL_HOST_SP());
#ifdef EMBED_SYSV
    c.fs_base = t->tp;
    uint64_t sp = c.r[4] = t->stack + STACK - 56;
    rl_st64(t->image->mem, sp, COOKIE);
    unsigned regs[] = {7, 6, 2, 1, 8, 9};
    for (unsigned i = 0; i < 6; ++i)
        c.r[regs[i]] = args[i];
    for (unsigned i = 6; i < 12; ++i)
        rl_st64(t->image->mem, sp + 8 * (i - 5), args[i]);
#else
    c.gs_base = t->tp;
    uint64_t sp = c.r[4] = t->stack + STACK - 104; /* return PC, home space, eight stack words */
    rl_st64(t->image->mem, sp, COOKIE);
    unsigned regs[] = {1, 2, 8, 9};
    for (unsigned i = 0; i < 4; ++i) {
        c.r[regs[i]] = args[i];
        c.xmm[i] = args[i];
    }
    for (unsigned i = 4; i < 12; ++i)
        rl_st64(t->image->mem, sp + 8 + 8*i, args[i]);
#endif
    int rc = execute(&c, pc);
    if (!rc)
        *out = c.r[0];
    else if (rc == THREAD_EXIT)
        *out = t->exit_code;
#ifdef EMBED_SYSV
    else if (t->image->fault) {
        const char *name = embed_gate_name(c.pc);
        restore_host(&t->caller);
        t->image->fault(t->image->user, rc, c.pc, name);
    }
#endif
    return rc;
}
/* CPUID: the runtime's own answer (cpus/x64/cpuid.c, compiled into the
 * product), which needs only a clock for RDTSC. */
uint64_t rl_clock_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000u + (uint64_t)ts.tv_nsec;
}

/* String instructions with every element checked: a rep stops at the first
 * address outside the instance, and the call fails with MEMORY. */
uint64_t embed_x64_str(rl_ctx *c, uint8_t *mem, uint32_t spec, uint64_t rsi, uint64_t rdi, uint64_t rcx, uint64_t rax,
                       uint64_t df)
{
    unsigned kind = spec & 15u, rep = (spec >> 4) & 15u, size = (spec >> 8) & 15u;
    uint64_t step = df ? (uint64_t)-(int64_t)size : size, count = rep ? rcx : 1;
    for (uint64_t done = 0; done < count; ++done) {
        int src = kind == 0 || kind == 2 || kind == 3, dst = kind != 2, write = kind <= 1;
        if ((src && !embed_access(c, rsi + done * step, size, 0, 1)) ||
            (dst && !embed_access(c, rdi + done * step, size, write, 1)))
            return done;
        uint64_t n = rl_x64_str(mem, spec & ~(15u << 4), rsi + done * step, rdi + done * step, 1, rax, df);
        if (kind >= 3 && rep) {
            uint64_t fl = rl_x64_strv(mem, spec, rsi + done * step, rdi + done * step, 1, rax, df);
            if ((rep == 1 && !(fl & 0x40u)) || (rep == 2 && (fl & 0x40u)))
                return done + 1;
        }
        (void)n;
    }
    return count;
}
/* A segment register load gives base 0 in 64-bit mode, as in the program
 * runtime (cpus/x64/x64.c). */
uint64_t rl_x64_load_seg(rl_ctx *c, unsigned seg, uint16_t sel) { return 0; }