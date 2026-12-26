/**
 * @file arm64.c
 * @brief The A64 CPU layer: the descriptor the core allocates contexts from,
 * FPCR (docs/abi.md section 10.1), the system-instruction entries of section
 * 10, the dispatch miss entry, rl_resume (section 7) and register summaries
 * for crash reports.
 */
#include "arm64.h"
#include <relift/finish.h>

#include <stdatomic.h>
#include <stddef.h>
#include <relift/arm64/fp_slow.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_exact = -1;
static int g_fpcr_const;
static unsigned g_va_bits = 39;
int rl_arm64_fp_flags_on;
int rl_arm64_trampoline_on;
int rl_arm64_fp_mxcsr_on;

int rl_arm64_exact_flags(void)
{
    if (g_exact < 0) {
        const char *e = getenv("RELIFT_FP_EXACT");
        g_exact = e && e[0] == '1';
    }
    return g_exact;
}

int rl_arm64_fp_flags(void) { return rl_arm64_fp_flags_on; }

void rl_arm64_set_trampoline(int on) { rl_arm64_trampoline_on = on != 0; }

int rl_arm64_trampoline(void) { return rl_arm64_trampoline_on; }

void rl_arm64_set_fp_flags(int on) { rl_arm64_fp_flags_on = on != 0; }

#if defined(__x86_64__)
/**
 * @brief The funnel of every host override function in the MXCSR mode (rl_dispatch_set_host_wrap): runs the function at
 * c->pc, the address every dispatch to a slot records first, on the host's default mode, and gives lifted code its mode
 * back.
 */
static uint64_t host_override(rl_ctx *c, uint8_t *mem)
{
    rl_fn f = rl_dispatch_host_fn(c->pc);
    if (RL_UNLIKELY(!f))
        return rl_dispatch_miss(c, mem);
    rl_arm64_host_enter_ctx(c, "a host override");
    uint64_t r = f(c, mem);
    rl_arm64_host_leave_ctx(c);
    return r;
}
#endif

int rl_arm64_fp_mxcsr_version_ok(int version) { return version == 0 || version == RL_FP_MXCSR_ENTRY_VERSION; }

void rl_arm64_set_fp_mxcsr(int version)
{
    if (!rl_arm64_fp_mxcsr_version_ok(version)) {
        rl_log(RL_LOG_ERROR, "fpcr",
               "this program was built with an older RL_FP_MXCSR_ENTRY (stamp %d, this runtime needs %d): its lifted "
               "calls between modules would run on the host's FP mode; rebuild the game with this relift",
               version, RL_FP_MXCSR_ENTRY_VERSION);
        rl_stop("fpcr", "incompatible RL_FP_MXCSR_ENTRY stamp %d, expected %d; rebuild the game",
                version, RL_FP_MXCSR_ENTRY_VERSION);
    }
#if defined(__x86_64__)
    rl_arm64_fp_mxcsr_on = version != 0;
    rl_dispatch_set_host_wrap(rl_arm64_fp_mxcsr_on ? host_override : NULL);
#else
    (void)version;
#endif
}

int rl_arm64_fp_mxcsr(void) { return rl_arm64_fp_mxcsr_on; }

void rl_arm64_fp_mode_bad(const char *where, uint32_t csr, uint32_t want)
{
    uint64_t key = 0xcbf29ce484222325ull;
    for (const char *p = where; *p; p++)
        key = (key ^ (uint8_t)*p) * 0x100000001b3ull;
    if (rl_once(key))
        rl_log(RL_LOG_ERROR, "fpcr",
               "MXCSR mode wrong at %s: MXCSR 0x%08x, its flush bits should be 0x%04x (a runtime entry or exit that "
               "does not keep the mode)",
               where, csr, want);
}

void rl_arm64_set_fpcr_const(int on)
{
    g_fpcr_const = on != 0;
    if (g_fpcr_const && rl_arm64_exact_flags())
        rl_log(RL_LOG_WARN, "fpcr",
               "RELIFT_FP_EXACT=1 has no effect: this build proved the FP mode constant and has no FPCR guards; "
               "rebuild with emit.fpcr-guards = true");
}

int rl_arm64_fpcr_const(void) { return g_fpcr_const; }

static void clear_reservation(rl_ctx *c) { rl_clrex(&c->excl); }

static void ctx_init(rl_ctx *c)
{
    if (c->thread)
        c->thread->release_context = clear_reservation;
    c->fpcr = RL_FPCR_DEFAULT | (rl_arm64_exact_flags() ? RL_FPCR_EXACT : 0u);
    c->time.budget = INT64_MAX;
}

static void bind(rl_ctx *c)
{
    rl_host_set_fpcr(c->fpcr);
    if (rl_arm64_fp_flags_on)
        rl_fp_host_clear();
}

static void describe(const rl_ctx *c, char *buf, size_t n)
{
    snprintf(buf, n, "lr 0x%llx, sp 0x%llx", (unsigned long long)c->x[30], (unsigned long long)c->sp);
}

static void regs(const rl_ctx *c, char *buf, size_t n)
{
    size_t k = 0;
    for (int i = 0; i < 31 && k < n; i++) {
        int w = snprintf(buf + k, n - k, "x%-2d %016llx%s", i, (unsigned long long)c->x[i], i % 4 == 3 || i == 30 ? "\n" : "  ");
        if (w < 0)
            break;
        k += (size_t)w;
    }
    if (k < n)
        snprintf(buf + k, n - k,
                 "sp  %016llx  pc  %016llx  nzcv %08x  fpcr %08x  fpsr %08x\ntpidr_el0 %016llx  tpidrro_el0 %016llx\n",
                 (unsigned long long)c->sp, (unsigned long long)c->pc, rl_nzcv(c), c->fpcr, c->fpsr,
                 (unsigned long long)c->tpidr_el0, (unsigned long long)c->tpidrro_el0);
}

static uint64_t call_site(const rl_ctx *c) { return c->x[30] >= 4 ? c->x[30] - 4 : RL_SITE_NONE; }

static void (*g_sp_hook)(rl_ctx *c, uint64_t sp);

void rl_arm64_sp_notify(void (*fn)(rl_ctx *c, uint64_t sp)) { __atomic_store_n(&g_sp_hook, fn, __ATOMIC_RELEASE); }

void rl_sp_left(rl_ctx *c, uint64_t sp)
{
    void (*fn)(rl_ctx *, uint64_t) = __atomic_load_n(&g_sp_hook, __ATOMIC_ACQUIRE);
    if (fn) {
        fn(c, sp);
        return;
    }
    c->stack_lo = 0;
    c->stack_hi = UINT64_MAX;
}

static const rl_cpu_desc g_arm64 = {
    .name = "arm64",
    .ctx_size = sizeof(rl_ctx),
    .ctx_align = _Alignof(rl_ctx),
    .common_offset = RL_ARM64_COMMON_OFFSET,
    .code_shift = RL_ARM64_CODE_SHIFT,
    .big_endian = false,
    .time_offset = offsetof(rl_ctx, time),
    .ctx_init = ctx_init,
    .bind = bind,
    .describe = describe,
    .regs = regs,
    .call_site = call_site,
};

const rl_cpu_desc *rl_arm64_cpu(void) { return &g_arm64; }

void rl_arm64_set_va_bits(unsigned bits) { g_va_bits = bits < 64 ? bits : 64; }

static int canonical(uint64_t a) { return g_va_bits >= 64 || a >> g_va_bits == 0; }

/** @brief Guest 4 KiB pages per chunk of the guarded-page bitmap. */
#define BTI_CHUNK_PAGES (1u << 12)

static _Atomic(uint64_t *) *g_bti_chunks;
static uint64_t g_bti_nchunks;
static _Atomic int g_bti_any;

static int bti_page_guarded(uint64_t page)
{
    uint64_t ci = page / BTI_CHUNK_PAGES;
    if (ci >= g_bti_nchunks)
        return 0;
    uint64_t *ck = atomic_load_explicit(&g_bti_chunks[ci], memory_order_acquire);
    if (!ck)
        return 0;
    uint32_t k = (uint32_t)(page % BTI_CHUNK_PAGES);
    return (int)(atomic_load_explicit((_Atomic uint64_t *)&ck[k / 64], memory_order_relaxed) >> (k % 64) & 1);
}

int rl_arm64_guarded(uint64_t addr)
{
    return atomic_load_explicit(&g_bti_any, memory_order_relaxed) && canonical(addr) && bti_page_guarded(addr >> 12);
}

void rl_arm64_set_guarded(uint64_t addr, uint64_t size, int on)
{
    if (!size || !canonical(addr) || (g_va_bits < 64 && size > (1ull << g_va_bits) - addr))
        return;
    uint64_t first = addr >> 12, end = (addr + size + 4095) >> 12;
    if (!g_bti_chunks) {
        if (!on)
            return;
        uint64_t n = g_va_bits >= 64 ? 1ull << 40 : (1ull << g_va_bits) / 4096 / BTI_CHUNK_PAGES;
        g_bti_chunks = calloc((size_t)n, sizeof *g_bti_chunks);
        if (!g_bti_chunks)
            return;
        g_bti_nchunks = n;
    }
    for (uint64_t p = first; p < end; p++) {
        uint64_t ci = p / BTI_CHUNK_PAGES;
        if (ci >= g_bti_nchunks)
            return;
        uint64_t *ck = atomic_load_explicit(&g_bti_chunks[ci], memory_order_acquire);
        if (!ck) {
            if (!on)
                continue;
            ck = calloc(BTI_CHUNK_PAGES / 64, sizeof *ck);
            if (!ck)
                return;
            atomic_store_explicit(&g_bti_chunks[ci], ck, memory_order_release);
        }
        uint32_t k = (uint32_t)(p % BTI_CHUNK_PAGES);
        _Atomic uint64_t *w = (_Atomic uint64_t *)&ck[k / 64];
        if (on)
            atomic_fetch_or_explicit(w, 1ull << (k % 64), memory_order_relaxed);
        else
            atomic_fetch_and_explicit(w, ~(1ull << (k % 64)), memory_order_relaxed);
    }
    if (on)
        atomic_store_explicit(&g_bti_any, 1, memory_order_relaxed);
}

int rl_bti_accepts(uint32_t insn, unsigned btype)
{
    if (btype == 0)
        return 1;
    if ((insn & 0xFFFFFF3Fu) == 0xD503241Fu) {
        switch (insn >> 6 & 3u) {
        case 0: return 0;
        case 1: return btype != 3;
        case 2: return btype != 2;
        default: return 1;
        }
    }
    if (insn == 0xD503233Fu || insn == 0xD503237Fu)
        return 1;
    return 0;
}

int rl_bti_fault(const uint8_t *mem, uint64_t pc, uint64_t target, uint32_t kind)
{
    if (!atomic_load_explicit(&g_bti_any, memory_order_relaxed) || !canonical(target) || (target & 3) || !bti_page_guarded(target >> 12))
        return 0;
    unsigned btype = kind == RL_BTI_BLR ? 2u : kind == RL_BTI_BR_X16 ? 1u : rl_arm64_guarded(pc) ? 3u : 1u;
    uint32_t insn;
    memcpy(&insn, mem + target, sizeof insn);
    return !rl_bti_accepts(insn, btype);
}

int rl_bti_stop(rl_ctx *c, uint8_t *mem, uint64_t pc, uint32_t insn)
{
    (void)mem;
    uint32_t mode = rl_arm64_host_enter();
    int r = rl_guest_stop_at(c, "branch target exception", pc,
                             "branch target exception: the indirect branch 0x%08x at guest pc 0x%llx lands on an instruction of a guarded page "
                             "that is not a matching BTI",
                             insn, (unsigned long long)pc);
    rl_arm64_host_leave(mode);
    return r;
}

static int abort_report(rl_ctx *c, uint64_t to, uint64_t from, int how)
{
    static const char *const kind[] = { "from the function entered at", "from the call at", "from the return or jump at" };
    rl_fault_log_word_sites("the return address", to);
    return rl_guest_fatal(c, "guest",
                          "instruction abort: return to 0x%llx %s guest pc 0x%llx, outside the %u-bit address space (a "
                          "failed pointer authentication of a return address gives such an address)",
                          (unsigned long long)to, kind[how], (unsigned long long)from, g_va_bits);
}

int rl_call_guest(rl_ctx *c, uint8_t *mem, uint64_t entry) { return rl_arm64_call_guest_to(c, mem, entry, c->x[30]); }

int rl_arm64_call_guest_to(rl_ctx *c, uint8_t *mem, uint64_t entry, uint64_t ra)
{
    uint64_t pc = entry;
    uint64_t outer_ra = c->entry_ra;
    uint32_t outer_set = c->entry_set;
    c->entry_ra = ra;
    c->entry_set = 1;
    uint32_t mode = rl_arm64_guest_enter(c->fpcr);
    int result = RL_OK;
    rl_fn enter = NULL;
    for (;;) {
        c->pc = pc;
        uint64_t to = (enter ? enter : rl_lookup(c, pc))(c, mem);
        enter = NULL;
        int call = 0;
        if (to == RL_PENDING && c->pend.kind != RL_PEND_NONE) {
            if (c->pend.kind == RL_PEND_RETURN) {
                c->pend.kind = RL_PEND_NONE;
                break;
            }
            if (c->pend.kind != RL_PEND_REDIRECT) {
                if (!outer_set && (enter = rl_unwind_entry(c, c->sp, rl_pad_resume)) != NULL) {
                    pc = c->pend.pc;
                    c->pend.kind = RL_PEND_NONE;
                    continue;
                }
                result = RL_PENDING;
                break;
            }
            to = c->pend.pc;
            c->pend.kind = RL_PEND_NONE;
            call = 1;
        }
        if (to == ra)
            break;
        if (!canonical(to)) {
            result = abort_report(c, to, call ? c->pc : pc, call ? 1 : 0);
            break;
        }
        pc = to;
    }
    rl_arm64_host_leave(mode);
    c->entry_ra = outer_ra;
    c->entry_set = outer_set;
    return result;
}

uint64_t rl_arm64_hook_call(rl_ctx *c, uint8_t *mem, uint64_t fn, uint64_t sp, const uint64_t *args, unsigned n,
                            rl_v128 *v0)
{
    unsigned char saved[offsetof(rl_ctx, pend)];
    memcpy(saved, c, sizeof saved);
    for (unsigned i = 0; i < 8; i++)
        c->x[i] = i < n ? args[i] : 0;
    c->x[30] = 0;
    c->sp = sp & ~(uint64_t)15;
    int r = rl_call_guest(c, mem, fn);
    if (r != RL_OK) {
        uint32_t kind = c->pend.kind, code = c->pend.code;
        c->pend.kind = RL_PEND_NONE;
        if (kind != RL_PEND_EXIT_PROCESS) {
            rl_guest_fatal(c, "mods", "the guest function 0x%llx that a hook called (rl_call) %s; a call from a hook must return",
                           (unsigned long long)fn, kind == RL_PEND_UNWIND ? "threw an exception out of it" : "ended its thread");
            code = c->pend.code;
            c->pend.kind = RL_PEND_NONE;
        }
        rl_process_exit(code);
    }
    uint64_t x0 = c->x[0];
    if (v0)
        *v0 = c->v[0];
    memcpy(c, saved, sizeof saved);
    return x0;
}

uint64_t rl_arm64_ret_elsewhere(rl_ctx *c, uint64_t to, uint64_t pc)
{
    if (to != RL_PENDING || c->pend.kind == RL_PEND_NONE) {
        c->pc = pc;
        c->pend.pc = to;
        c->pend.code = 0;
        if (to != RL_PENDING && rl_dispatch_find_ctx(c, to) == rl_pad_resume) {
            c->pend.sp = c->sp;
            c->pend.kind = RL_PEND_UNWIND;
        } else {
            c->pend.sp = RL_SP_NONE;
            c->pend.kind = RL_PEND_REDIRECT;
        }
    }
    return RL_PENDING;
}

uint64_t rl_dispatch_miss(rl_ctx *c, uint8_t *mem)
{
    rl_fn f;
    if (!canonical(c->pc)) {
        rl_fault_log_word_sites("the guest pc", c->pc);
        return rl_guest_fatal(c, "guest",
                              "instruction abort: fetch from guest pc 0x%llx, outside the %u-bit address space (a failed "
                              "pointer authentication of a return address gives such an address)",
                              (unsigned long long)c->pc, g_va_bits);
    }
    uint64_t at;
    int rt = rl_rtcode_miss(c, mem, c->pc, &at);
    if (rt == 2 && (f = rl_dispatch_find_ctx(c, c->pc)) != NULL)
        RL_MUSTTAIL return f(c, mem);
    if (rt == 0 || rt == 1)
        return rt ? RL_PENDING : at;
    rl_miss_info m = rl_core_miss_classify(c, c->pc, RL_HOST_RETURN_ADDRESS());
    rl_arm64_host_enter_ctx(c, "a dispatch miss");
    f = rl_core_miss_load(c, &m, c->fpcr);
    if (!f) {
        int r = rl_core_miss_at(c, mem, &m);
        rl_arm64_host_leave_ctx(c);
        return (uint64_t)r;
    }
    rl_arm64_host_leave_ctx(c);
    RL_MUSTTAIL return f(c, mem);
}

uint64_t rl_dispatch_jump_miss(rl_ctx *c, uint8_t *mem)
{
    const uint32_t call = c->pend.code == RL_CALL_MARK;
    c->pend.code = 0;
    if (c->entry_set && c->pc == c->entry_ra)
        return c->pc;
    if (!canonical(c->pc)) {
        abort_report(c, c->pc, c->pend.pc, 2);
        return RL_PENDING;
    }
    uint64_t at;
    int rt = rl_rtcode_miss(c, mem, c->pc, &at);
    rl_fn f;
    if (rt == 2 && (f = rl_dispatch_find_ctx(c, c->pc)) != NULL) {
        c->pend.pc = 0;
        RL_MUSTTAIL return f(c, mem);
    }
    if (rt == 0 || rt == 1) {
        c->pend.pc = 0;
        return rt ? RL_PENDING : at;
    }
    rl_miss_info m = { c->pc, c->pend.pc, call ? RL_MISS_CALL : RL_MISS_JUMP, 0 };
    c->pend.pc = 0;
    rl_arm64_host_enter_ctx(c, "a dispatch jump miss");
    f = rl_core_miss_load(c, &m, c->fpcr);
    if (!f) {
        int r = rl_core_miss_at(c, mem, &m);
        rl_arm64_host_leave_ctx(c);
        return (uint64_t)r;
    }
    rl_arm64_host_leave_ctx(c);
    RL_MUSTTAIL return f(c, mem);
}

static rl_arm64_safepoint_hook *g_safepoint;

void rl_arm64_set_safepoint_hook(rl_arm64_safepoint_hook *hook) { g_safepoint = hook; }

uint64_t rl_arm64_preempt_resume(rl_ctx *c, uint8_t *mem)
{
    rl_preempt_clear(c);
    uint64_t pc = c->pc;
    if (g_safepoint) {
        uint32_t mode = rl_arm64_host_enter();
        int r = g_safepoint(c, mem);
        rl_arm64_host_leave(mode);
        if (r != RL_OK)
            return RL_PENDING;
    }
    RL_JUMP(pc, pc);
}

uint64_t rl_dispatch_cold(rl_ctx *c, uint8_t *mem)
{
    rl_arm64_host_enter_ctx(c, "the cold copy's entry");
    rl_fn f = rl_core_cold(c->pc);
    if (!f) {
        int r = rl_core_miss(c, mem, c->pc, RL_HOST_RETURN_ADDRESS());
        rl_arm64_host_leave_ctx(c);
        return (uint64_t)r;
    }
    rl_arm64_host_leave_ctx(c);
    RL_MUSTTAIL return f(c, mem);
}

int rl_resume(rl_ctx *c, uint8_t *mem, const rl_resume_regs *r)
{
    (void)mem;
    memcpy(c->x, r->x, sizeof c->x);
    c->sp = r->sp;
    for (int i = 0; i < 8; i++)
        c->v[8 + i].d[0] = r->d8_15[i];
    c->pend.pc = r->pc;
    c->pend.sp = rl_arm64_trampoline_on ? RL_SP_NONE : r->sp;
    c->pend.kind = rl_arm64_trampoline_on ? RL_PEND_REDIRECT : RL_PEND_UNWIND;
    c->pend.code = 0;
    return RL_PENDING;
}

uint64_t rl_pad_resume(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    c->pend.pc = c->pc;
    c->pend.sp = c->sp;
    c->pend.kind = RL_PEND_UNWIND;
    c->pend.code = 0;
    return RL_PENDING;
}

uint64_t rl_mrs_cntpct(rl_ctx *c)
{
    (void)c;
    uint32_t mode = rl_arm64_host_enter();
    uint64_t t = rl_ns_to_ticks(rl_guest_clock_ns());
    rl_arm64_host_leave(mode);
    return t;
}

uint64_t rl_mrs_cntfrq(void)
{
    const rl_guest_desc *g = rl_core_guest();
    return g ? g->tick_hz : RL_CNTFRQ;
}

void rl_msr_fpcr(rl_ctx *c, uint64_t v)
{
    uint32_t f = ((uint32_t)v & RL_FPCR_GUEST) | (c->fpcr & RL_FPCR_EXACT);
    c->fpcr = f;
    if (c->thread == rl_thread_current())
        rl_host_set_fpcr(f);
    if ((f & RL_FPCR_MODE) != (RL_FPCR_DEFAULT & RL_FPCR_MODE) && rl_once(0x4650435200000000ull | (f & RL_FPCR_MODE))) {
        if (g_fpcr_const)
            rl_log(RL_LOG_ERROR, "fpcr",
                   "guest set FPCR 0x%08x, which the build proved it never does: lifted code ignores the mode; "
                   "rebuild with emit.fpcr-guards = true and report it",
                   f);
        else
            rl_log(RL_LOG_WARN, "fpcr", "guest set FPCR 0x%08x: a mode the lifted code was not generated for", f);
    }
}

void rl_wfe(rl_ctx *c)
{
    (void)c;
    rl_host_yield();
}

const char *rl_arm64_insn_kind(uint32_t insn, char *buf, size_t n)
{
    if ((insn & 0xFFFF0000u) == 0)
        snprintf(buf, n, "UDF #%u", insn & 0xFFFFu);
    else if ((insn & 0xFFE0001Fu) == 0xD4200000u)
        snprintf(buf, n, "BRK #%u", (insn >> 5) & 0xFFFFu);
    else if ((insn & 0xFFE0001Fu) == 0xD4400000u)
        snprintf(buf, n, "HLT #%u", (insn >> 5) & 0xFFFFu);
    else
        snprintf(buf, n, "unliftable");
    return buf;
}

static rl_arm64_brk_hook *g_brk_hook;

void rl_arm64_set_brk_hook(rl_arm64_brk_hook *hook) { __atomic_store_n(&g_brk_hook, hook, __ATOMIC_RELEASE); }

int rl_brk(rl_ctx *c, uint8_t *mem, uint32_t imm)
{
    rl_arm64_brk_hook *hook = __atomic_load_n(&g_brk_hook, __ATOMIC_ACQUIRE);
    if (hook) {
        int h = hook(c, mem, imm);
        if (h >= 0)
            return h;
    }
    uint32_t mode = rl_arm64_host_enter();
    int r = rl_guest_fatal(c, "breakpoint", "breakpoint BRK #%u", imm);
    rl_arm64_host_leave(mode);
    return r;
}

static rl_arm64_fault_hook *g_fault_hook;

void rl_arm64_set_fault_hook(rl_arm64_fault_hook *hook) { __atomic_store_n(&g_fault_hook, hook, __ATOMIC_RELEASE); }

static int fault_hook(rl_ctx *c, uint8_t *mem, int kind, uint64_t pc, uint32_t insn)
{
    rl_arm64_fault_hook *hook = __atomic_load_n(&g_fault_hook, __ATOMIC_ACQUIRE);
    return hook ? hook(c, mem, kind, pc, insn) : -1;
}

int rl_align_fault(rl_ctx *c, uint8_t *mem, uint64_t pc, uint32_t insn)
{
    int h = fault_hook(c, mem, RL_ARM64_FAULT_ALIGN, pc, insn);
    if (h >= 0)
        return h;
    uint32_t rn = insn >> 5 & 31u;
    uint64_t base = rn == 31 ? c->sp : c->x[rn];
    char reg[8];
    if (rn == 31)
        snprintf(reg, sizeof reg, "sp");
    else
        snprintf(reg, sizeof reg, "x%u", rn);
    uint32_t mode = rl_arm64_host_enter();
    int r = rl_guest_stop_at(c, "alignment fault", pc,
                             "alignment fault: the atomic, ordered or exclusive access 0x%08x through %s = 0x%llx is not "
                             "naturally aligned, at guest pc 0x%llx",
                             insn, reg, (unsigned long long)base, (unsigned long long)pc);
    rl_arm64_host_leave(mode);
    return r;
}

int rl_pac_fault(rl_ctx *c, uint8_t *mem, uint64_t pc, uint32_t insn)
{
    (void)mem;
    uint32_t mode = rl_arm64_host_enter();
    int r = rl_guest_stop_at(c, "pointer authentication fault", pc,
                             "pointer authentication fault: the authentication 0x%08x failed on a CPU with FEAT_FPAC, at guest pc 0x%llx", insn,
                             (unsigned long long)pc);
    rl_arm64_host_leave(mode);
    return r;
}

int rl_undefined(rl_ctx *c, uint8_t *mem, uint64_t pc, uint32_t insn)
{
    char kind[32];
    int h = fault_hook(c, mem, RL_ARM64_FAULT_UNDEFINED, pc, insn);
    if (h >= 0)
        return h;
    uint32_t mode = rl_arm64_host_enter();
    int r = rl_guest_stop_at(c, "undefined instruction", pc, "undefined instruction 0x%08x (%s) at guest pc 0x%llx", insn,
                             rl_arm64_insn_kind(insn, kind, sizeof kind), (unsigned long long)pc);
    rl_arm64_host_leave(mode);
    return r;
}

int rl_undefined_trap(rl_ctx *c, uint8_t *mem)
{
    uint32_t insn;
    memcpy(&insn, mem + c->pc, sizeof insn);
    return rl_undefined(c, mem, c->pc, insn);
}

uint32_t rl_excl_gen[RL_EXCL_GENS];
uint32_t rl_excl_open[RL_EXCL_GENS];

#ifdef RL_EXCL_STATS
uint64_t rl_excl_stats[8];

void rl_excl_stats_tick(void)
{
    fprintf(stderr, "[relift excl] attempts %llu, no monitor %llu, generation %llu, value %llu, ok %llu\n",
            (unsigned long long)rl_excl_stats[0], (unsigned long long)rl_excl_stats[1], (unsigned long long)rl_excl_stats[2],
            (unsigned long long)rl_excl_stats[3], (unsigned long long)rl_excl_stats[4]);
}
#endif
/**
 * The A64 entries of the run-time code engine (runtime/core/rtcode.c, docs/abi.md section 6.1): the same slow-path
 * calls Arm64::guard_slow gives lifted code. rl_rtcode_trap is the guest layer's, beside its rl_svc.
 */

int rl_rtcode_leaves(rl_ctx *c, uint64_t pc)
{
    return (c->entry_set && pc == c->entry_ra) || rl_dispatch_find_ctx(c, pc) != NULL;
}

int rl_rtcode_slow(rl_ctx *c, uint8_t *mem, uint32_t code, uint64_t pc, uint64_t insn)
{
    switch (code) {
    case RL_SLOW_FPCR:
    case RL_SLOW_FLAGS:
        return rl_fp_slow(c, mem, pc, (uint32_t)insn);
    case RL_SLOW_ALIGN:
        return rl_align_fault(c, mem, pc, (uint32_t)insn);
    default:
        return rl_undefined(c, mem, pc, (uint32_t)insn);
    }
}

uint64_t rl_rtcode_enter(rl_ctx *c, uint8_t *mem)
{
    uint64_t at;
    int rt = rl_rtcode_miss(c, mem, c->pc, &at);
    rl_fn f;
    if (rt == 2 && (f = rl_dispatch_find_ctx(c, c->pc)) != NULL)
        RL_MUSTTAIL return f(c, mem);
    if (rt == 0 || rt == 1)
        return rt ? RL_PENDING : at;
    return rl_dispatch_miss(c, mem);
}

int rl_rtcode_direct(void) { return !rl_arm64_trampoline_on; }

int rl_rtcode_call(rl_ctx *c, uint8_t *mem, uint64_t target, uint64_t *back)
{
    *back = c->x[30];
    return rl_call_guest(c, mem, target);
}

int rl_rtcode_due(rl_ctx *c) { return rl_time_spent(&c->time); }

int rl_rtcode_poll(rl_ctx *c, uint8_t *mem, uint64_t pc)
{
    rl_preempt_clear(c);
    c->pc = pc;
    return g_safepoint && g_safepoint(c, mem) != RL_OK ? RL_PENDING : RL_OK;
}