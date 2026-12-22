/**
 * @file rtcode.c
 * @brief The CPU-independent C side of the run-time code engine (docs/abi.md
 * section 6.1): guest memory and code pages as the engine (relift-rtcode, a
 * Rust static library a build links when its program may write code) sees
 * them, its stop reports, its counters, and the registration that makes the
 * dispatch miss paths run code written at run time through it.
 */
#include "core.h"
#include "crash.h"

#include <stdlib.h>
#include <string.h>

static rl_rtcode_run_fn *g_engine;
static rl_rtcode_counts_fn *g_counts;
static int (*g_generated)(uint64_t addr);

void rl_rtcode_set_identity(int (*generated)(uint64_t addr)) { g_generated = generated; }

static uint64_t g_runs;
static uint64_t g_runs_lifted;
static const uint64_t *g_interpret;
static uint32_t g_interpret_count;

void rl_rtcode_set_interpret(const uint64_t *entries, uint32_t count)
{
    g_interpret = entries;
    g_interpret_count = count;
}

void rl_rtcode_apply_interpret(void)
{
    for (uint32_t i = 0; i < g_interpret_count; i++)
        if (rl_code_interpret(g_interpret[i]) != 0)
            rl_log(RL_LOG_WARN, "rtcode", "no lifted function at 0x%llx to run as code written at run time",
                   (unsigned long long)g_interpret[i]);
}

/** @brief The counters at process exit, when RELIFT_STATS is set to anything but 0. */
static void report_at_exit(void)
{
    const char *e = getenv("RELIFT_STATS");
    if (e && *e && strcmp(e, "0") != 0)
        rl_rtcode_report();
}

void rl_rtcode_set_engine(rl_rtcode_run_fn *run, rl_rtcode_counts_fn *counts)
{
    g_counts = counts;
    __atomic_store_n(&g_engine, run, __ATOMIC_RELEASE);
    rl_at_process_exit(report_at_exit);
}

void rl_rtcode_report(void)
{
    uint64_t n[4] = { 0, 0, 0, 0 };
    if (g_counts)
        g_counts(n);
    rl_cw_stats w = rl_cw_stats_get();
    rl_log(RL_LOG_INFO, "rtcode",
           "code written at run time: %llu instructions interpreted in %llu runs (%llu of them on pages of lifted code written over "
           "or named by the build), %llu traces (%llu stale); %llu write "
           "faults, %llu page invalidations, %u pages of lifted code written, %llu given back",
           (unsigned long long)n[1], (unsigned long long)n[2],
           (unsigned long long)__atomic_load_n(&g_runs_lifted, __ATOMIC_RELAXED), (unsigned long long)n[0],
           (unsigned long long)n[3],
           (unsigned long long)w.faults, (unsigned long long)w.invalidations,
           __atomic_load_n(&rl_code_rewritten, __ATOMIC_RELAXED), (unsigned long long)w.restores);
}

rl_rtcode_run_fn *rl_rtcode_engine(void) { return __atomic_load_n(&g_engine, __ATOMIC_ACQUIRE); }

/** @brief Copies n bytes from src to dst, one of which is guest memory, catching a guest fault: 0, or -1 with *at set. */
static int guarded_copy(void *dst, const void *src, size_t n, uint64_t *at)
{
    rl_fault_catch fc;
    rl_fault_catch *prev = rl_fault_arm(&fc);
    int rc = 0;
    if (RL_FAULT_SETJMP(fc.jb) == 0) {
        volatile uint8_t *d = dst;
        const volatile uint8_t *s = src;
        for (size_t i = 0; i < n; i++)
            d[i] = s[i];
    } else {
        rc = -1;
        *at = fc.fault.guest_addr;
    }
    rl_fault_disarm(prev);
    return rc;
}

int rl_rtcode_mem_read(uint64_t addr, void *buf, size_t n, uint64_t *at)
{
    uint8_t *base = rl_mem_base();
    if ((!base && !g_generated) || addr + n < addr)
        return *at = addr, -1;
    return guarded_copy(buf, (void *)((uintptr_t)base + addr), n, at);
}

int rl_rtcode_mem_write(uint64_t addr, const void *buf, size_t n, uint64_t *at)
{
    uint8_t *base = rl_mem_base();
    if ((!base && !g_generated) || addr + n < addr)
        return *at = addr, -1;
    return guarded_copy((void *)((uintptr_t)base + addr), buf, n, at);
}

static rl_cw_page code_page(uint64_t addr)
{
    if (g_generated)
        return (rl_cw_page){ .kind = g_generated(addr) ? RL_CW_RUN : RL_CW_NONE };
    return rl_cw_query(addr);
}

uint32_t rl_rtcode_page(uint64_t addr, uint32_t *gen)
{
    rl_cw_page p = code_page(addr);
    rl_fn_hit h;
    if (p.kind == RL_CW_FILE && p.pristine && !rl_dispatch_find(addr) && rl_fn_find_guest(addr, &h) &&
        rl_code_rewrite(h.fn->guest_addr, h.fn->guest_addr + h.fn->guest_size))
        p = rl_cw_query(addr);
    *gen = p.gen;
    bool checked = g_generated || rl_cw_checked(addr);
    return (uint32_t)p.kind | (p.pristine ? RL_RTCODE_PRISTINE : 0u) | (checked ? RL_RTCODE_CHECKED : 0u);
}

uint64_t rl_rtcode_page_size(void)
{
    const rl_guest_desc *g = rl_core_guest();
    return g ? g->page_size : 4096;
}

void rl_rtcode_stop(rl_ctx *c, uint64_t pc, uint32_t kind, uint64_t insn, uint64_t addr, int write, const char *msg)
{
    switch (kind) {
    case RL_RTCODE_UNDEFINED:
        rl_guest_stop_at(c, "undefined instruction", pc,
                         "undefined instruction 0x%llx in code written at run time at guest pc 0x%llx: %s",
                         (unsigned long long)insn, (unsigned long long)pc, msg ? msg : "");
        break;
    case RL_RTCODE_FAULT:
        if (g_generated) {
            rl_common(c)->pend = (rl_pending){ .pc = pc, .sp = addr, .kind = RL_PEND_RTCODE_FAULT, .code = write != 0 };
            break;
        }
        rl_guest_stop_at(c, "memory fault", pc,
                         "%s guest address 0x%llx faulted in code written at run time at guest pc 0x%llx",
                         write ? "a write to" : "a read of", (unsigned long long)addr, (unsigned long long)pc);
        break;
    default:
        rl_guest_stop_at(c, "unsupported instruction", pc,
                         "code written at run time at guest pc 0x%llx cannot run: %s", (unsigned long long)pc,
                         msg ? msg : "");
        break;
    }
}

int rl_rtcode_miss(rl_ctx *c, uint8_t *mem, uint64_t pc, uint64_t *at)
{
    rl_rtcode_run_fn *run = rl_rtcode_engine();
    if (!run)
        return -1;
    rl_cw_page p = code_page(pc);
    if (p.kind == RL_CW_NONE || (p.kind == RL_CW_FILE && p.pristine))
        return -1;
    if (p.kind == RL_CW_FILE && rl_cw_try_restore(pc))
        return 2;
    __atomic_add_fetch(&g_runs, 1, __ATOMIC_RELAXED);
    if (p.kind == RL_CW_FILE)
        __atomic_add_fetch(&g_runs_lifted, 1, __ATOMIC_RELAXED);
    int rc = run(c, mem, pc, at) == 0 ? 0 : 1;
    if (rl_cfg()->trace_os)
        rl_log(RL_LOG_INFO, "rtcode", "ran 0x%llx: %s 0x%llx", (unsigned long long)pc, rc ? "pending" : "at",
               (unsigned long long)(rc ? 0 : *at));
    return rc;
}

uint64_t rl_rtcode_entries(void) { return __atomic_load_n(&g_runs, __ATOMIC_RELAXED); }
