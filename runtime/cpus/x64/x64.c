/**
 * @file x64.c
 * @brief The x86-64 CPU layer: the descriptor the core allocates contexts
 * from, the host entry into lifted code and its return check, dispatch
 * misses, traps (SYSCALL's RCX and R11 among them), the RFLAGS, FXSAVE and
 * YMM forms of the context, and the string instructions.
 */
#include "x64.h"

#include <stdio.h>
#include <string.h>

static rl_x64_trap_hook *g_trap;
static int (*g_safepoint)(rl_ctx *c, uint8_t *mem);
static rl_x64_miss_hook *g_miss;
static int g_trampoline;
static unsigned g_address_bits = 47;

void rl_x64_set_trap_hook(rl_x64_trap_hook *hook) { g_trap = hook; }

void rl_x64_set_miss_hook(rl_x64_miss_hook *hook) { g_miss = hook; }

void rl_x64_set_trampoline(int on) { g_trampoline = on != 0; }

bool rl_x64_trampoline(void) { return g_trampoline != 0; }

void rl_x64_set_safepoint_hook(int (*hook)(rl_ctx *c, uint8_t *mem)) { g_safepoint = hook; }

int rl_x64_safepoint(rl_ctx *c, uint8_t *mem) { return g_safepoint ? g_safepoint(c, mem) : RL_OK; }

void rl_x64_set_address_bits(unsigned bits) { g_address_bits = bits < 64 ? bits : 64; }

unsigned rl_x64_address_bits(void) { return g_address_bits; }

uint64_t rl_x64_xcr0(void) { return RL_X64_XF_X87 | RL_X64_XF_SSE; }

uint32_t rl_x64_cpuid_1_edx(void) { return 0x178BFBFFu; }

/** @brief RFLAGS from the context's flag bytes (bit 1 always set). */
static uint64_t rflags(const rl_ctx *c)
{
    return (uint64_t)c->cf | 2u | (uint64_t)c->pf << 2 | (uint64_t)c->af << 4 | (uint64_t)c->zf << 6 |
           (uint64_t)c->sf << 7 | (uint64_t)c->tf << 8 | (uint64_t)c->if_ << 9 | (uint64_t)c->df << 10 |
           (uint64_t)c->of << 11 | (uint64_t)(c->iopl & 3u) << 12 | (uint64_t)c->nt << 14 | (uint64_t)c->rf << 16 |
           (uint64_t)c->ac << 18 | (uint64_t)c->id << 21;
}

/** @brief Sets the context's flag bytes from RFLAGS f. */
static void set_rflags(rl_ctx *c, uint64_t f)
{
    c->cf = f & 1u;
    c->pf = f >> 2 & 1u;
    c->af = f >> 4 & 1u;
    c->zf = f >> 6 & 1u;
    c->sf = f >> 7 & 1u;
    c->tf = f >> 8 & 1u;
    c->if_ = f >> 9 & 1u;
    c->df = f >> 10 & 1u;
    c->of = f >> 11 & 1u;
    c->iopl = f >> 12 & 3u;
    c->nt = f >> 14 & 1u;
    c->rf = f >> 16 & 1u;
    c->ac = f >> 18 & 1u;
    c->id = f >> 21 & 1u;
}

static void ctx_init(rl_ctx *c)
{
    c->mxcsr = RL_X64_MXCSR_DEFAULT;
    c->fcw = RL_X64_FCW_DEFAULT;
    c->ftw = 0xFFFFu;
    c->if_ = 1;
    c->seg[1] = 0x33;
    c->seg[2] = 0x2B;
    c->time.budget = INT64_MAX;
}

static void describe(const rl_ctx *c, char *buf, size_t n)
{
    snprintf(buf, n, "rip 0x%016llx, rsp 0x%016llx", (unsigned long long)c->pc, (unsigned long long)c->r[4]);
}

static void regs(const rl_ctx *c, char *buf, size_t n)
{
    static const char *const names[16] = { "rax", "rcx", "rdx", "rbx", "rsp", "rbp", "rsi", "rdi",
                                           "r8",  "r9",  "r10", "r11", "r12", "r13", "r14", "r15" };
    size_t k = 0;
    for (int i = 0; i < 16 && k < n; i++) {
        int w = snprintf(buf + k, n - k, "%-3s %016llx%s", names[i], (unsigned long long)c->r[i], i % 4 == 3 ? "\n" : "  ");
        if (w < 0)
            break;
        k += (size_t)w;
    }
    if (k < n)
        snprintf(buf + k, n - k, "rip %016llx  rflags %08llx  fs_base %016llx  gs_base %016llx  mxcsr %08x\n",
                 (unsigned long long)c->pc, (unsigned long long)rflags(c), (unsigned long long)c->fs_base,
                 (unsigned long long)c->gs_base, c->mxcsr);
}

static const rl_cpu_desc g_x64 = {
    .name = "x64",
    .ctx_size = sizeof(rl_ctx),
    .ctx_align = _Alignof(rl_ctx),
    .common_offset = RL_X64_COMMON_OFFSET,
    .code_shift = RL_X64_CODE_SHIFT,
    .big_endian = false,
    .time_offset = offsetof(rl_ctx, time),
    .ctx_init = ctx_init,
    .describe = describe,
    .regs = regs,
};

const rl_cpu_desc *rl_x64_cpu(void) { return &g_x64; }

/**
 * @brief Runs the guest from entry until it returns to ra (when has_ra) or leaves with a pending record. Without a
 * return address (a thread's first entry) no transfer ends the run: the word on top of the guest stack is whatever the
 * stack's memory held, and a transfer to that value is not a return (a Go thread's g0 stack top holds stale return
 * addresses of reused goroutine stacks).
 */
static int run_guest(rl_ctx *c, uint8_t *mem, uint64_t entry, bool has_ra)
{
    uint64_t ra = has_ra ? rl_ld64(mem, c->r[4]) : 0;
    uint64_t pc = entry;
    uint64_t outer_ra = c->entry_ra;
    uint64_t outer_set = c->entry_set;
    uint64_t outer_floor = c->host_floor;
    c->entry_ra = ra;
    c->entry_set = has_ra;
    c->host_floor = rl_host_floor(outer_floor, RL_HOST_SP());
    int result = RL_OK;
    for (;;) {
        c->pc = pc;
        uint64_t to = rl_lookup(c, pc)(c, mem);
        if (to == RL_PENDING && c->pend.kind != RL_PEND_NONE) {
            if (c->pend.kind == RL_PEND_RETURN) {
                c->pend.kind = RL_PEND_NONE;
                break;
            }
            if (c->pend.kind != RL_PEND_REDIRECT) {
                result = RL_PENDING;
                break;
            }
            to = c->pend.pc;
            c->pend.kind = RL_PEND_NONE;
        }
        if (has_ra && to == ra)
            break;
        pc = to;
    }
    if (has_ra)
        c->pc = ra;
    c->entry_ra = outer_ra;
    c->entry_set = outer_set;
    c->host_floor = outer_floor;
    return result;
}

int rl_call_guest(rl_ctx *c, uint8_t *mem, uint64_t entry) { return run_guest(c, mem, entry, true); }

int rl_x64_call_guest(rl_ctx *c, uint8_t *mem, uint64_t entry) { return rl_call_guest(c, mem, entry); }

int rl_x64_start_guest(rl_ctx *c, uint8_t *mem, uint64_t entry) { return run_guest(c, mem, entry, false); }

uint64_t rl_x64_ret_elsewhere(rl_ctx *c, uint64_t to, uint64_t pc)
{
    if (to != RL_PENDING || c->pend.kind == RL_PEND_NONE) {
        c->pc = pc;
        c->pend.pc = to;
        c->pend.code = 0;
        c->pend.sp = RL_SP_NONE;
        c->pend.kind = RL_PEND_REDIRECT;
    }
    return RL_PENDING;
}

uint64_t rl_rtcode_enter(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    return (uint64_t)rl_guest_fatal(c, "code",
                                    "the lifted function at 0x%llx was written over, and x86-64 programs have no "
                                    "run-time code engine to run its new bytes",
                                    (unsigned long long)c->pc);
}

uint64_t rl_x64_pad_resume(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    c->pend.pc = c->pc;
    c->pend.sp = c->r[RL_X64_RSP];
    c->pend.kind = RL_PEND_UNWIND;
    c->pend.code = 0;
    return RL_PENDING;
}

static rl_u128 (*g_desc)(unsigned which);

void rl_x64_set_desc_hook(rl_u128 (*hook)(unsigned which)) { g_desc = hook; }

rl_u128 rl_x64_desc(unsigned which) { return g_desc ? g_desc(which) : 0; }

uint64_t rl_dispatch_miss(rl_ctx *c, uint8_t *mem)
{
    rl_fn h = g_miss ? g_miss(c, c->pc) : NULL;
    if (h)
        RL_MUSTTAIL return h(c, mem);
    rl_miss_info m = rl_core_miss_classify(c, c->pc, (uintptr_t)__builtin_return_address(0));
    rl_fn f = rl_core_miss_load(c, &m, c->mxcsr);
    if (f)
        RL_MUSTTAIL return f(c, mem);
    return rl_core_miss_at(c, mem, &m);
}

uint64_t rl_dispatch_jump_miss(rl_ctx *c, uint8_t *mem)
{
    const uint32_t call = c->pend.code == RL_CALL_MARK;
    c->pend.code = 0;
    if (c->entry_set && c->pc == c->entry_ra)
        return c->pc;
    rl_fn h = g_miss ? g_miss(c, c->pc) : NULL;
    if (h) {
        c->pend.pc = 0;
        RL_MUSTTAIL return h(c, mem);
    }
    rl_miss_info m = { c->pc, c->pend.pc, call ? RL_MISS_CALL : RL_MISS_JUMP, 0 };
    c->pend.pc = 0;
    rl_fn f = rl_core_miss_load(c, &m, c->mxcsr);
    if (f)
        RL_MUSTTAIL return f(c, mem);
    return rl_core_miss_at(c, mem, &m);
}

int rl_x64_trap(rl_ctx *c, uint8_t *mem, uint32_t code)
{
    if (code == RL_X64_TRAP_SYSCALL) {
        c->r[1] = c->pc;
        c->r[11] = rflags(c) & ~(uint64_t)(1u << 16);
    }
    if (g_trap)
        return g_trap(c, mem, code);
    if (code >= RL_X64_INT_BASE && code < RL_X64_INT_BASE + 0x100u)
        return rl_guest_fatal(c, "trap", "INT 0x%02x at guest pc 0x%016llx with no guest layer to take it",
                              code - RL_X64_INT_BASE, (unsigned long long)c->pc);
    if (code >= RL_X64_FAULT_BASE && code < RL_X64_FAULT_BASE + 0x20u)
        return rl_guest_fatal(c, "trap", "exception %u at guest pc 0x%016llx with no guest layer to take it",
                              code - RL_X64_FAULT_BASE, (unsigned long long)c->pc);
    return rl_guest_fatal(c, "trap", "trap 0x%x at guest pc 0x%016llx with no guest layer to take it", code,
                          (unsigned long long)c->pc);
}

int rl_x64_guard_trap(rl_ctx *c, uint8_t *mem, uint32_t code, uint64_t pc)
{
    c->pc = pc;
    return rl_x64_trap(c, mem, code);
}

int rl_undefined(rl_ctx *c, uint8_t *mem, uint64_t pc, uint64_t insn)
{
    (void)mem;
    uint8_t b[8];
    for (int i = 0; i < 8; i++)
        b[i] = (uint8_t)(insn >> (56 - 8 * i));
    return rl_guest_stop_at(c, "undefined instruction", pc,
                            "unliftable instruction %02x %02x %02x %02x %02x %02x %02x %02x at guest pc 0x%016llx", b[0],
                            b[1], b[2], b[3], b[4], b[5], b[6], b[7], (unsigned long long)pc);
}

uint64_t rl_x64_preempt_resume(rl_ctx *c, uint8_t *mem)
{
    rl_preempt_clear(c);
    uint64_t pc = c->pc;
    if (g_safepoint && g_safepoint(c, mem) != RL_OK)
        return RL_PENDING;
    RL_JUMP(pc, pc);
}

uint64_t rl_x64_load_seg(rl_ctx *c, unsigned seg, uint16_t sel)
{
    (void)c;
    (void)seg;
    (void)sel;
    return 0;
}

void rl_x64_regs_get(const rl_ctx *c, rl_x64_regs *r)
{
    memset(r, 0, sizeof *r);
    memcpy(r->r, c->r, sizeof r->r);
    r->rip = c->pc;
    r->rflags = rflags(c);
    r->es = c->seg[0];
    r->cs = c->seg[1];
    r->ss = c->seg[2];
    r->ds = c->seg[3];
    r->fs = c->seg[4];
    r->gs = c->seg[5];
    r->fs_base = c->fs_base;
    r->gs_base = c->gs_base;
}

void rl_x64_regs_set(rl_ctx *c, const rl_x64_regs *r)
{
    memcpy(c->r, r->r, sizeof c->r);
    c->pc = r->rip;
    set_rflags(c, r->rflags);
    c->seg[0] = r->es;
    c->seg[1] = r->cs;
    c->seg[2] = r->ss;
    c->seg[3] = r->ds;
    c->seg[4] = r->fs;
    c->seg[5] = r->gs;
    c->fs_base = r->fs_base;
    c->gs_base = r->gs_base;
}

/** @brief The x87 tag of the 80-bit value v: 0 valid, 1 zero, 2 special (NaN, infinity, denormal, unnormal). */
static unsigned x87_tag(rl_u128 v)
{
    uint64_t mant = (uint64_t)v;
    unsigned exp = (unsigned)(v >> 64) & 0x7FFFu;
    if (exp == 0)
        return mant == 0 ? 1u : 2u;
    if (exp == 0x7FFFu || !(mant >> 63))
        return 2u;
    return 0u;
}

void rl_x64_fx_get(const rl_ctx *c, uint8_t fx[512])
{
    memset(fx, 0, 512);
    memcpy(fx + 0, &c->fcw, 2);
    memcpy(fx + 2, &c->fsw, 2);
    uint8_t abridged = 0;
    for (unsigned i = 0; i < 8; i++)
        if ((c->ftw >> (2 * i) & 3u) != 3u)
            abridged |= (uint8_t)(1u << i);
    fx[4] = abridged;
    memcpy(fx + 6, &c->fop, 2);
    memcpy(fx + 8, &c->fip, 8);
    memcpy(fx + 16, &c->fdp, 8);
    memcpy(fx + 24, &c->mxcsr, 4);
    uint32_t mask = 0xFFFFu;
    memcpy(fx + 28, &mask, 4);
    unsigned top = c->fsw >> 11 & 7u;
    for (unsigned i = 0; i < 8; i++)
        memcpy(fx + 32 + 16 * i, &c->st[(top + i) & 7u], 10);
    for (unsigned i = 0; i < 16; i++)
        memcpy(fx + 160 + 16 * i, &c->xmm[i], 16);
}

void rl_x64_fx_set(rl_ctx *c, const uint8_t fx[512])
{
    memcpy(&c->fcw, fx + 0, 2);
    memcpy(&c->fsw, fx + 2, 2);
    memcpy(&c->fop, fx + 6, 2);
    c->fop &= 0x7FFu;
    memcpy(&c->fip, fx + 8, 8);
    memcpy(&c->fdp, fx + 16, 8);
    memcpy(&c->mxcsr, fx + 24, 4);
    c->mxcsr &= 0xFFFFu;
    unsigned top = c->fsw >> 11 & 7u;
    for (unsigned i = 0; i < 8; i++) {
        rl_u128 v = 0;
        memcpy(&v, fx + 32 + 16 * i, 10);
        c->st[(top + i) & 7u] = v;
    }
    uint16_t ftw = 0;
    for (unsigned p = 0; p < 8; p++) {
        unsigned tag = fx[4] >> p & 1u ? x87_tag(c->st[p]) : 3u;
        ftw |= (uint16_t)(tag << (2 * p));
    }
    c->ftw = ftw;
    for (unsigned i = 0; i < 16; i++)
        memcpy(&c->xmm[i], fx + 160 + 16 * i, 16);
}

void rl_x64_ymmh_get(const rl_ctx *c, uint8_t ymmh[256])
{
    for (unsigned i = 0; i < 16; i++)
        memcpy(ymmh + 16 * i, &c->ymmh[i], 16);
}

void rl_x64_ymmh_set(rl_ctx *c, const uint8_t ymmh[256])
{
    for (unsigned i = 0; i < 16; i++)
        memcpy(&c->ymmh[i], ymmh + 16 * i, 16);
}

/** @brief Reads size (1, 2, 4 or 8) bytes of guest memory at a, little-endian. */
static uint64_t str_ld(const uint8_t *mem, uint64_t a, unsigned size)
{
    uint64_t v = 0;
    memcpy(&v, RL_X64_HOST(mem, a), size);
    return v;
}

/** @brief The RFLAGS bits CF, PF, AF, ZF, SF and OF of `x - y` at size bytes, as CMP gives them. */
static uint64_t str_cmp_flags(uint64_t x, uint64_t y, unsigned size)
{
    unsigned bits = 8 * size;
    uint64_t m = bits == 64 ? ~(uint64_t)0 : ((uint64_t)1 << bits) - 1u;
    uint64_t r = (x - y) & m;
    uint64_t sign = (uint64_t)1 << (bits - 1);
    uint64_t fl = 0;
    fl |= (uint64_t)((x & m) < (y & m));
    fl |= (uint64_t)((__builtin_popcount((unsigned)(r & 0xffu)) & 1) == 0) << 2;
    fl |= (uint64_t)(((x ^ y ^ r) & 0x10u) != 0) << 4;
    fl |= (uint64_t)(r == 0) << 6;
    fl |= (uint64_t)((r & sign) != 0) << 7;
    fl |= (uint64_t)((((x ^ y) & (x ^ r)) & sign) != 0) << 11;
    return fl;
}

/** @brief The mask of size bytes. */
static uint64_t str_mask(unsigned size) { return size == 8 ? ~(uint64_t)0 : ((uint64_t)1 << (8 * size)) - 1u; }

uint64_t rl_x64_str(uint8_t *mem, uint32_t spec, uint64_t rsi, uint64_t rdi, uint64_t rcx, uint64_t rax, uint64_t df)
{
    unsigned kind = spec & 15u, rep = (spec >> 4) & 15u, size = (spec >> 8) & 15u;
    uint64_t step = df ? (uint64_t)-(int64_t)size : size;
    uint64_t count = rep ? rcx : 1;
    uint64_t done = 0;
    while (done < count) {
        done++;
        switch (kind) {
        case 0: {
            uint64_t v = str_ld(mem, rsi, size);
            memcpy(RL_X64_HOST(mem, rdi), &v, size);
            rsi += step;
            rdi += step;
            break;
        }
        case 1:
            memcpy(RL_X64_HOST(mem, rdi), &rax, size);
            rdi += step;
            break;
        case 2:
            rsi += step;
            break;
        case 3: {
            uint64_t fl = str_cmp_flags(str_ld(mem, rsi, size), str_ld(mem, rdi, size), size);
            rsi += step;
            rdi += step;
            if ((rep == 1 && !(fl & 0x40u)) || (rep == 2 && (fl & 0x40u)))
                return done;
            break;
        }
        default: {
            uint64_t fl = str_cmp_flags(rax & str_mask(size), str_ld(mem, rdi, size), size);
            rdi += step;
            if ((rep == 1 && !(fl & 0x40u)) || (rep == 2 && (fl & 0x40u)))
                return done;
            break;
        }
        }
    }
    return done;
}

uint64_t rl_x64_strv(uint8_t *mem, uint32_t spec, uint64_t rsi, uint64_t rdi, uint64_t n, uint64_t rax, uint64_t df)
{
    unsigned kind = spec & 15u, size = (spec >> 8) & 15u;
    if (n == 0)
        return kind == 2 ? rax : 0;
    uint64_t step = df ? (uint64_t)-(int64_t)size : size;
    uint64_t back = (n - 1) * step;
    if (kind == 2) {
        uint64_t v = str_ld(mem, rsi + back, size);
        if (size == 4)
            return v;
        return (rax & ~str_mask(size)) | v;
    }
    if (kind == 3)
        return str_cmp_flags(str_ld(mem, rsi + back, size), str_ld(mem, rdi + back, size), size);
    return str_cmp_flags(rax & str_mask(size), str_ld(mem, rdi + back, size), size);
}
