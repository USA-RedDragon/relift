/**
 * @file x86.c
 * @brief The IA-32 CPU layer: the descriptor the core allocates contexts
 * from, the host entry into lifted code and its return check, dispatch
 * misses, traps, the EFLAGS and FXSAVE forms of the context, and the state
 * accessors of the library wrappers.
 */
#include "x86.h"

#include <stdio.h>
#include <string.h>

static rl_x86_trap_hook *g_trap;
static int (*g_safepoint)(rl_ctx *c, uint8_t *mem);
static int g_trampoline;

void rl_x86_set_trap_hook(rl_x86_trap_hook *hook) { g_trap = hook; }

void rl_x86_set_trampoline(int on) { g_trampoline = on != 0; }

bool rl_x86_trampoline(void) { return g_trampoline != 0; }

void rl_x86_set_safepoint_hook(int (*hook)(rl_ctx *c, uint8_t *mem)) { g_safepoint = hook; }

static void ctx_init(rl_ctx *c)
{
    c->mxcsr = RL_X86_MXCSR_DEFAULT;
    c->fcw = RL_X86_FCW_DEFAULT;
    c->ftw = 0xFFFFu;
    c->if_ = 1;
    c->seg[0] = 0x2B;
    c->seg[1] = 0x23;
    c->seg[2] = 0x2B;
    c->seg[3] = 0x2B;
    c->time.budget = INT64_MAX;
}

static void describe(const rl_ctx *c, char *buf, size_t n)
{
    snprintf(buf, n, "eip 0x%08x, esp 0x%08x", c->pc, c->r[4]);
}

static void regs(const rl_ctx *c, char *buf, size_t n)
{
    static const char *const names[8] = { "eax", "ecx", "edx", "ebx", "esp", "ebp", "esi", "edi" };
    size_t k = 0;
    for (int i = 0; i < 8 && k < n; i++) {
        int w = snprintf(buf + k, n - k, "%s %08x%s", names[i], c->r[i], i % 4 == 3 ? "\n" : "  ");
        if (w < 0)
            break;
        k += (size_t)w;
    }
    if (k < n)
        snprintf(buf + k, n - k, "eip %08x  eflags %08x  fs_base %08x  gs_base %08x  mxcsr %08x  fcw %04x  fsw %04x\n",
                 c->pc, rl_x86_eflags(c), c->fs_base, c->gs_base, c->mxcsr, c->fcw, c->fsw);
}

static const rl_cpu_desc g_x86 = {
    .name = "x86",
    .ctx_size = sizeof(rl_ctx),
    .ctx_align = _Alignof(rl_ctx),
    .common_offset = RL_X86_COMMON_OFFSET,
    .code_shift = RL_X86_CODE_SHIFT,
    .big_endian = false,
    .time_offset = offsetof(rl_ctx, time),
    .ctx_init = ctx_init,
    .describe = describe,
    .regs = regs,
};

const rl_cpu_desc *rl_x86_cpu(void) { return &g_x86; }

int rl_call_guest(rl_ctx *c, uint8_t *mem, uint64_t entry)
{
    uint32_t ra = rl_ld32(mem, c->r[4]);
    uint32_t pc = (uint32_t)entry;
    uint32_t outer_ra = c->entry_ra;
    uint32_t outer_set = c->entry_set;
    c->entry_ra = ra;
    c->entry_set = 1;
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
        if ((uint32_t)to == ra)
            break;
        pc = (uint32_t)to;
    }
    c->pc = ra;
    c->entry_ra = outer_ra;
    c->entry_set = outer_set;
    return result;
}

int rl_x86_call_guest(rl_ctx *c, uint8_t *mem, uint32_t entry) { return rl_call_guest(c, mem, entry); }

uint64_t rl_x86_ret_elsewhere(rl_ctx *c, uint64_t to, uint64_t pc)
{
    if (to != RL_PENDING || c->pend.kind == RL_PEND_NONE) {
        c->pc = (uint32_t)pc;
        c->pend.pc = to;
        c->pend.code = 0;
        c->pend.sp = RL_SP_NONE;
        c->pend.kind = RL_PEND_REDIRECT;
    }
    return RL_PENDING;
}

uint64_t rl_dispatch_miss(rl_ctx *c, uint8_t *mem)
{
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
    rl_miss_info m = { c->pc, c->pend.pc, call ? RL_MISS_CALL : RL_MISS_JUMP, 0 };
    c->pend.pc = 0;
    rl_fn f = rl_core_miss_load(c, &m, c->mxcsr);
    if (f)
        RL_MUSTTAIL return f(c, mem);
    return rl_core_miss_at(c, mem, &m);
}

int rl_x86_trap(rl_ctx *c, uint8_t *mem, uint32_t code)
{
    if (code == RL_X86_TRAP_FP_UNMASKED)
        return rl_guest_fatal(c, "trap",
                              "floating-point exceptions unmasked (MXCSR 0x%08x, FCW 0x%04x) at guest pc 0x%08x: "
                              "relift does not lift unmasked floating-point exceptions yet",
                              c->mxcsr, c->fcw, c->pc);
    if (g_trap)
        return g_trap(c, mem, code);
    if (code >= RL_X86_INT_BASE && code < RL_X86_INT_BASE + 0x100u)
        return rl_guest_fatal(c, "trap", "INT 0x%02x at guest pc 0x%08x with no guest layer to take it",
                              code - RL_X86_INT_BASE, c->pc);
    if (code >= RL_X86_FAULT_BASE && code < RL_X86_FAULT_BASE + 0x20u)
        return rl_guest_fatal(c, "trap", "exception %u at guest pc 0x%08x with no guest layer to take it",
                              code - RL_X86_FAULT_BASE, c->pc);
    return rl_guest_fatal(c, "trap", "trap 0x%x at guest pc 0x%08x with no guest layer to take it", code, c->pc);
}

int rl_undefined(rl_ctx *c, uint8_t *mem, uint64_t pc, uint64_t insn)
{
    (void)mem;
    uint8_t b[8];
    for (int i = 0; i < 8; i++)
        b[i] = (uint8_t)(insn >> (56 - 8 * i));
    return rl_guest_stop_at(c, "undefined instruction", pc,
                            "unliftable instruction %02x %02x %02x %02x %02x %02x %02x %02x at guest pc 0x%08llx", b[0],
                            b[1], b[2], b[3], b[4], b[5], b[6], b[7], (unsigned long long)pc);
}

uint32_t rl_x86_eflags(const rl_ctx *c)
{
    return (uint32_t)c->cf | 2u | (uint32_t)c->pf << 2 | (uint32_t)c->af << 4 | (uint32_t)c->zf << 6 |
           (uint32_t)c->sf << 7 | (uint32_t)c->tf << 8 | (uint32_t)c->if_ << 9 | (uint32_t)c->df << 10 |
           (uint32_t)c->of << 11 | (uint32_t)(c->iopl & 3u) << 12 | (uint32_t)c->nt << 14 | (uint32_t)c->rf << 16 |
           (uint32_t)c->ac << 18 | (uint32_t)c->id << 21;
}

void rl_x86_set_eflags(rl_ctx *c, uint32_t f)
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

void rl_x86_regs_get(const rl_ctx *c, rl_x86_regs *r)
{
    memset(r, 0, sizeof *r);
    r->eax = c->r[0];
    r->ecx = c->r[1];
    r->edx = c->r[2];
    r->ebx = c->r[3];
    r->esp = c->r[4];
    r->ebp = c->r[5];
    r->esi = c->r[6];
    r->edi = c->r[7];
    r->eip = c->pc;
    r->eflags = rl_x86_eflags(c);
    r->es = c->seg[0];
    r->cs = c->seg[1];
    r->ss = c->seg[2];
    r->ds = c->seg[3];
    r->fs = c->seg[4];
    r->gs = c->seg[5];
    r->fs_base = c->fs_base;
    r->gs_base = c->gs_base;
    memcpy(r->tls_base, c->tls_base, sizeof r->tls_base);
    r->tls_used = (uint8_t)c->tls_used;
}

void rl_x86_regs_set(rl_ctx *c, const rl_x86_regs *r)
{
    c->r[0] = r->eax;
    c->r[1] = r->ecx;
    c->r[2] = r->edx;
    c->r[3] = r->ebx;
    c->r[4] = r->esp;
    c->r[5] = r->ebp;
    c->r[6] = r->esi;
    c->r[7] = r->edi;
    c->pc = r->eip;
    rl_x86_set_eflags(c, r->eflags);
    c->seg[0] = r->es;
    c->seg[1] = r->cs;
    c->seg[2] = r->ss;
    c->seg[3] = r->ds;
    c->seg[4] = r->fs;
    c->seg[5] = r->gs;
    c->fs_base = r->fs_base;
    c->gs_base = r->gs_base;
    memcpy(c->tls_base, r->tls_base, sizeof c->tls_base);
    c->tls_used = r->tls_used;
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

void rl_x86_fx_get(const rl_ctx *c, uint8_t fx[512])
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
    memcpy(fx + 8, &c->fip, 4);
    memcpy(fx + 12, &c->fcs, 2);
    memcpy(fx + 16, &c->fdp, 4);
    memcpy(fx + 20, &c->fds, 2);
    memcpy(fx + 24, &c->mxcsr, 4);
    uint32_t mask = 0xFFFFu;
    memcpy(fx + 28, &mask, 4);
    unsigned top = c->fsw >> 11 & 7u;
    for (unsigned i = 0; i < 8; i++)
        memcpy(fx + 32 + 16 * i, &c->st[(top + i) & 7u], 10);
    for (unsigned i = 0; i < 8; i++)
        memcpy(fx + 160 + 16 * i, &c->xmm[i], 16);
}

void rl_x86_fx_set(rl_ctx *c, const uint8_t fx[512])
{
    memcpy(&c->fcw, fx + 0, 2);
    memcpy(&c->fsw, fx + 2, 2);
    memcpy(&c->fop, fx + 6, 2);
    c->fop &= 0x7FFu;
    memcpy(&c->fip, fx + 8, 4);
    memcpy(&c->fcs, fx + 12, 2);
    memcpy(&c->fdp, fx + 16, 4);
    memcpy(&c->fds, fx + 20, 2);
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
    for (unsigned i = 0; i < 8; i++)
        memcpy(&c->xmm[i], fx + 160 + 16 * i, 16);
}

uint32_t tg_i386_esp(rl_ctx *c) { return c->r[4]; }

void tg_i386_set_eax(rl_ctx *c, uint32_t v) { c->r[0] = v; }

void tg_i386_set_edx(rl_ctx *c, uint32_t v) { c->r[2] = v; }

void tg_i386_push_x87(rl_ctx *c, const uint8_t v[10])
{
    unsigned top = ((c->fsw >> 11) - 1u) & 7u;
    rl_u128 x = 0;
    memcpy(&x, v, 10);
    c->st[top] = x;
    c->fsw = (uint16_t)((c->fsw & ~(7u << 11)) | top << 11);
    c->ftw = (uint16_t)((c->ftw & ~(3u << (2 * top))) | x87_tag(x) << (2 * top));
}

uint64_t tg_i386_return(rl_ctx *c, uint8_t *mem, uint32_t pop)
{
    uint32_t ret = rl_ld32(mem, c->r[4]);
    c->r[4] += 4u + pop;
    return ret;
}

uint32_t tg_i386_call_guest(rl_ctx *c, uint8_t *mem, uint32_t fn, const uint32_t *slots, unsigned n, uint32_t *edx)
{
    uint32_t esp = c->r[4];
    uint32_t sp = esp - 4u * n;
    for (unsigned i = 0; i < n; i++)
        rl_st32(mem, sp + 4u * i, slots[i]);
    sp -= 4u;
    rl_st32(mem, sp, RL_X86_CALL_SENTINEL);
    c->r[4] = sp;
    int rc = rl_call_guest(c, mem, fn);
    c->r[4] = esp;
    if (rc != RL_OK)
        rl_guest_fatal(c, "thunk", "a guest callback at 0x%08x did not return to its host caller", fn);
    if (edx)
        *edx = c->r[2];
    return c->r[0];
}

uint64_t rl_x86_preempt_resume(rl_ctx *c, uint8_t *mem)
{
    rl_preempt_clear(c);
    uint32_t pc = c->pc;
    if (g_safepoint && g_safepoint(c, mem) != RL_OK)
        return RL_PENDING;
    RL_JUMP(pc, pc);
}

int rl_x86_guard_trap(rl_ctx *c, uint8_t *mem, uint32_t code, uint64_t pc)
{
    c->pc = (uint32_t)pc;
    return rl_x86_trap(c, mem, code);
}

/** @brief Reads size (1, 2 or 4) bytes of guest memory at a, little-endian. */
static uint32_t str_ld(const uint8_t *mem, uint32_t a, unsigned size)
{
    uint32_t v = 0;
    memcpy(&v, mem + a, size);
    return v;
}

/** @brief The EFLAGS bits CF, PF, AF, ZF, SF and OF of `x - y` at size bytes, as CMP gives them. */
static uint32_t str_cmp_flags(uint32_t x, uint32_t y, unsigned size)
{
    unsigned bits = 8 * size;
    uint32_t m = bits == 32 ? 0xffffffffu : (1u << bits) - 1u;
    uint32_t r = (x - y) & m;
    uint32_t sign = 1u << (bits - 1);
    uint32_t fl = 0;
    fl |= (uint32_t)((x & m) < (y & m));
    fl |= (uint32_t)((__builtin_popcount(r & 0xffu) & 1) == 0) << 2;
    fl |= (uint32_t)(((x ^ y ^ r) & 0x10u) != 0) << 4;
    fl |= (uint32_t)(r == 0) << 6;
    fl |= (uint32_t)((r & sign) != 0) << 7;
    fl |= (uint32_t)((((x ^ y) & (x ^ r)) & sign) != 0) << 11;
    return fl;
}

uint32_t rl_x86_str(uint8_t *mem, uint32_t spec, uint32_t esi, uint32_t edi, uint32_t ecx, uint32_t eax, uint32_t df)
{
    unsigned kind = spec & 15u, rep = (spec >> 4) & 15u, size = (spec >> 8) & 15u;
    uint32_t step = df ? (uint32_t)-(int32_t)size : size;
    uint32_t count = rep ? ecx : 1;
    uint32_t done = 0;
    while (done < count) {
        done++;
        switch (kind) {
        case 0: {
            uint32_t v = str_ld(mem, esi, size);
            memcpy(mem + edi, &v, size);
            esi += step;
            edi += step;
            break;
        }
        case 1:
            memcpy(mem + edi, &eax, size);
            edi += step;
            break;
        case 2:
            (void)str_ld(mem, esi, size);
            esi += step;
            break;
        case 3: {
            uint32_t fl = str_cmp_flags(str_ld(mem, esi, size), str_ld(mem, edi, size), size);
            esi += step;
            edi += step;
            if (rep == 1 && !(fl & 0x40u))
                return done;
            if (rep == 2 && (fl & 0x40u))
                return done;
            break;
        }
        default: {
            uint32_t m = size == 4 ? 0xffffffffu : (1u << (8 * size)) - 1u;
            uint32_t fl = str_cmp_flags(eax & m, str_ld(mem, edi, size), size);
            edi += step;
            if (rep == 1 && !(fl & 0x40u))
                return done;
            if (rep == 2 && (fl & 0x40u))
                return done;
            break;
        }
        }
    }
    return done;
}

uint32_t rl_x86_strv(uint8_t *mem, uint32_t spec, uint32_t esi, uint32_t edi, uint32_t n, uint32_t eax, uint32_t df)
{
    unsigned kind = spec & 15u, size = (spec >> 8) & 15u;
    if (n == 0)
        return kind == 2 ? eax : 0;
    uint32_t step = df ? (uint32_t)-(int32_t)size : size;
    uint32_t back = (n - 1) * step;
    if (kind == 2) {
        uint32_t v = str_ld(mem, esi + back, size);
        uint32_t m = size == 4 ? 0xffffffffu : (1u << (8 * size)) - 1u;
        return (eax & ~m) | v;
    }
    if (kind == 3)
        return str_cmp_flags(str_ld(mem, esi + back, size), str_ld(mem, edi + back, size), size);
    uint32_t m = size == 4 ? 0xffffffffu : (1u << (8 * size)) - 1u;
    return str_cmp_flags(eax & m, str_ld(mem, edi + back, size), size);
}

uint64_t rl_x86_rdtsc(void) { return rl_clock_ns(); }

#if defined(__x86_64__) || defined(__i386__)
#include <cpuid.h>
#define RL_X86_HOST 1
#endif
#include <stdlib.h>

/** @brief Extended leaf 0x80000001 EDX bits that duplicate the baseline of leaf 1 (FPU, TSC, CX8, CMOV, MMX, FXSR). */
#define CPUID_EXT_EDX_KEEP ((1u << 0) | (1u << 4) | (1u << 8) | (1u << 15) | (1u << 23) | (1u << 24))

/** @brief The fixed model CPU: a "GenuineIntel" family 6 part with only the lifted features. */
static uint32_t model_cpuid(uint32_t leaf, unsigned reg, uint32_t edx1, uint32_t ecx1)
{
    uint32_t r[4] = { 0, 0, 0, 0 };
    if (leaf == 0) {
        r[0] = 1;
        r[1] = 0x756e6547; /* "Genu" */
        r[3] = 0x49656e69; /* "ineI" */
        r[2] = 0x6c65746e; /* "ntel" */
    } else if (leaf == 1) {
        r[0] = 0x00000633;
        r[2] = ecx1;
        r[3] = edx1;
    } else if (leaf == 0x80000000u) {
        r[0] = 0x80000000u;
    }
    return r[reg];
}

uint32_t rl_x86_cpuid(uint32_t leaf, uint32_t sub, unsigned reg, uint32_t edx1, uint32_t ecx1)
{
    if (reg >= 4)
        return 0;
    (void)sub; /* only the host's leaves 2 to 4 read the subleaf */
#ifdef RL_X86_HOST
    static int pinned = -1;
    if (pinned < 0) {
        const char *e = getenv("RELIFT_CPUID");
        pinned = e && strcmp(e, "model") == 0;
    }
    if (!pinned) {
        uint32_t r[4];
        uint32_t max = __get_cpuid_max(0, NULL), emax = __get_cpuid_max(0x80000000u, NULL);
        if (leaf == 0) {
            __cpuid(0, r[0], r[1], r[2], r[3]);
            r[0] = r[0] < 4 ? r[0] : 4;
            return r[reg];
        }
        if (leaf == 1 && max >= 1) {
            __cpuid(1, r[0], r[1], r[2], r[3]);
            r[1] &= 0x00ffffffu;
            r[2] &= ecx1;
            r[3] &= edx1;
            return r[reg];
        }
        if ((leaf == 2 || leaf == 3 || leaf == 4) && leaf <= max) {
            __cpuid_count(leaf, sub, r[0], r[1], r[2], r[3]);
            return r[reg];
        }
        if (leaf >= 0x80000000u && leaf <= 0x80000004u && leaf != 0x80000001u && leaf <= emax) {
            __cpuid(leaf, r[0], r[1], r[2], r[3]);
            if (leaf == 0x80000000u)
                r[0] = 0x80000004u;
            return r[reg];
        }
        if (leaf == 0x80000001u && leaf <= emax) {
            __cpuid(leaf, r[0], r[1], r[2], r[3]);
            r[2] = 0;
            r[3] &= CPUID_EXT_EDX_KEEP & edx1;
            return r[reg];
        }
        return 0;
    }
#endif
    return model_cpuid(leaf, reg, edx1, ecx1);
}
