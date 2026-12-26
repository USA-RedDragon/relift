/**
 * @file cpu.c
 * @brief The lifted-code entries of relift/vita/run.h other than the import
 * and SVC calls: the exclusive monitor, the hints, CP15, the TLS register and
 * the VFP's privileged and short-vector paths.
 *
 * The exclusive monitor keeps each thread's reservation (address, size and
 * the value LDREX read); STREX stores with a host compare-and-swap against
 * that value, so it fails when another thread changed the word in between,
 * as the global monitor makes it fail after another core's store.
 */
#include "vita.h"

#include <stdarg.h>
#include <stdio.h>

/** @brief relift-cpu-arm32's CP15 key of c<crn>, c<crm>, opc1, opc2. */
#define KEY(opc1, crn, crm, opc2) (1u << 14 | (uint32_t)(opc1) << 11 | (uint32_t)(crn) << 7 | (uint32_t)(crm) << 3 | (uint32_t)(opc2))

#define KEY_DSB KEY(0, 7, 10, 4)
#define KEY_DMB KEY(0, 7, 10, 5)
#define KEY_ISB KEY(0, 7, 5, 4)
#define KEY_TID_RW KEY(0, 13, 0, 2)
#define KEY_TID_RO KEY(0, 13, 0, 3)

/** @brief Stops the program from an entry that cannot return RL_PENDING: the report, the process's end, and this thread parks. */
static _Noreturn RL_PRINTF(2, 3) void stop(rl_ctx *c, const char *fmt, ...)
{
    char what[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(what, sizeof what, fmt, ap);
    va_end(ap);
    uint32_t code = rl_stop_code(c, "vita", "%s", what);
    vita_lock();
    vita_process_exit(code);
    vita_park();
}

static void key_name(uint32_t k, char *buf, size_t n)
{
    snprintf(buf, n, "p15, %u, c%u, c%u, %u", (k >> 11) & 7u, (k >> 7) & 15u, (k >> 3) & 15u, k & 7u);
}

int rl_vita_cond_fail(rl_ctx *c, uint8_t *mem, uint64_t next)
{
    (void)c;
    (void)mem;
    (void)next;
    return RL_OK;
}

uint64_t rl_vita_excl_load(rl_ctx *c, uint8_t *mem, uint32_t a, unsigned n)
{
    vita_thread *t = vita_self(c);
    uint8_t *p = mem + a;
    uint64_t v;
    switch (n) {
    case 1:
        v = __atomic_load_n(p, __ATOMIC_SEQ_CST);
        break;
    case 2:
        v = __atomic_load_n((uint16_t *)(void *)p, __ATOMIC_SEQ_CST);
        break;
    case 4:
        v = __atomic_load_n((uint32_t *)(void *)p, __ATOMIC_SEQ_CST);
        break;
    default:
        v = __atomic_load_n((uint64_t *)(void *)p, __ATOMIC_SEQ_CST);
        break;
    }
    if (t) {
        t->excl = true;
        t->excl_addr = a;
        t->excl_size = n;
        t->excl_value = v;
    }
    return v;
}

uint32_t rl_vita_excl_store(rl_ctx *c, uint8_t *mem, uint32_t a, unsigned n, uint64_t v)
{
    vita_thread *t = vita_self(c);
    if (!t || !t->excl || t->excl_addr != a || t->excl_size != n)
        return 1u;
    t->excl = false;
    uint8_t *p = mem + a;
    bool ok;
    switch (n) {
    case 1: {
        uint8_t e = (uint8_t)t->excl_value;
        ok = __atomic_compare_exchange_n(p, &e, (uint8_t)v, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
        break;
    }
    case 2: {
        uint16_t e = (uint16_t)t->excl_value;
        ok = __atomic_compare_exchange_n((uint16_t *)(void *)p, &e, (uint16_t)v, false, __ATOMIC_SEQ_CST,
                                         __ATOMIC_SEQ_CST);
        break;
    }
    case 4: {
        uint32_t e = (uint32_t)t->excl_value;
        ok = __atomic_compare_exchange_n((uint32_t *)(void *)p, &e, (uint32_t)v, false, __ATOMIC_SEQ_CST,
                                         __ATOMIC_SEQ_CST);
        break;
    }
    default: {
        uint64_t e = t->excl_value;
        ok = __atomic_compare_exchange_n((uint64_t *)(void *)p, &e, v, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
        break;
    }
    }
    return ok ? 0u : 1u;
}

void rl_vita_clrex(rl_ctx *c, unsigned g)
{
    vita_thread *t = vita_self(c);
    if (g && t)
        t->excl = false;
}

void rl_vita_yield(rl_ctx *c, unsigned g)
{
    (void)c;
    (void)g;
}

void rl_vita_wfe(rl_ctx *c, unsigned g)
{
    (void)c;
    if (g)
        rl_host_yield();
}

void rl_vita_wfi(rl_ctx *c, unsigned g)
{
    if (g)
        stop(c, "WFI in user mode (an application may not wait for interrupts)");
}

void rl_vita_sev(rl_ctx *c, unsigned g)
{
    (void)c;
    (void)g;
}

uint32_t rl_vita_cp_read(rl_ctx *c, uint32_t k)
{
    vita_thread *t = vita_self(c);
    if (k == KEY_TID_RW)
        return t ? t->tid_rw : 0u;
    if (k == KEY_TID_RO)
        return t ? t->tls : 0u;
    char n[48];
    key_name(k, n, sizeof n);
    stop(c, "MRC %s: a user-mode program may not read this CP15 register", n);
}

void rl_vita_cp_write(rl_ctx *c, uint32_t k, uint32_t v, unsigned g)
{
    if (!g)
        return;
    if (k == KEY_DMB || k == KEY_DSB || k == KEY_ISB) {
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        return;
    }
    if (k == KEY_TID_RW) {
        vita_thread *t = vita_self(c);
        if (t)
            t->tid_rw = v;
        return;
    }
    char n[48];
    key_name(k, n, sizeof n);
    stop(c, "MCR %s: a user-mode program may not write this CP15 register", n);
}

uint64_t rl_vita_cp_read64(rl_ctx *c, uint32_t k)
{
    stop(c, "MRRC p15 (key 0x%x): a user-mode program has no 64-bit CP15 registers", k);
}

void rl_vita_cp_write64(rl_ctx *c, uint32_t k, uint64_t v, unsigned g)
{
    (void)v;
    if (g)
        stop(c, "MCRR p15 (key 0x%x): a user-mode program has no 64-bit CP15 registers", k);
}

uint32_t rl_vita_tls(rl_ctx *c)
{
    vita_thread *t = vita_self(c);
    return t ? t->tls : 0u;
}

uint32_t rl_vita_fpexc_read(rl_ctx *c)
{
    stop(c, "VMRS FPEXC: a user-mode program may not read FPEXC");
}

void rl_vita_fpexc_write(rl_ctx *c, uint32_t v, unsigned g)
{
    if (g)
        stop(c, "VMSR FPEXC (0x%08x): a user-mode program may not write FPEXC", v);
}

int rl_vita_vfp_vector(rl_ctx *c, uint8_t *mem, uint64_t pc, uint32_t insn)
{
    (void)mem;
    uint32_t len = (c->fpscr_ctrl >> 16) & 7u, stride = (c->fpscr_ctrl >> 20) & 3u;
    return rl_guest_stop_at(c, "unsupported instruction", pc,
                            "VFP short-vector instruction 0x%08x at guest pc 0x%08llx with FPSCR LEN %u STRIDE %u: "
                            "short-vector mode is not lifted",
                            insn, (unsigned long long)pc, len + 1u, stride == 3u ? 2u : 1u);
}
