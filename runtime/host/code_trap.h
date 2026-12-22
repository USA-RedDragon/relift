#if defined(RL_DEBUG_STUB) && !defined(RELIFT_HOST_CODE_TRAP_H)
#define RELIFT_HOST_CODE_TRAP_H

#if (defined(__linux__) || defined(__APPLE__)) && (defined(__x86_64__) || defined(__aarch64__))
#include "code_swap.h"
#include <errno.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#if defined(__linux__)
#include <sys/stat.h>
#include <ucontext.h>
#endif
#include <unistd.h>
#include "code_park.h"

#if defined(__aarch64__)

#define TRAP_LEN 4
static const uint32_t TRAP_INSN = 0xd4200000u | 0x7e5u << 5;
#else
#define TRAP_LEN 1
static const uint32_t TRAP_INSN = 0xccu;
#endif

#include "code_failure.h"

static _Noreturn void patch_failed(int fd)
{
    static const char msg[] = "relift: gdb: cannot quiesce threads or replace host code for a breakpoint\n";
    code_failed(fd, msg, sizeof msg - 1);
}

static bool rl_host_trap_replace(uint8_t *p, uint32_t v, uint32_t *out)
{
    int saved_errno = errno;
    int diagnostic = patch_diagnostic();
    long size = sysconf(_SC_PAGESIZE);
    if (size <= 0)
        patch_failed(diagnostic);
    uintptr_t pg = (uintptr_t)size;
    void *page = (void *)((uintptr_t)p & ~(pg - 1));
    size_t len = (uintptr_t)p + TRAP_LEN - (uintptr_t)page <= pg ? pg : 2 * pg;
    uint32_t original = 0;
    memcpy(&original, p, TRAP_LEN);

    uint8_t *copy = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (copy == MAP_FAILED)
        patch_failed(diagnostic);
    memcpy(copy, page, len);
    memcpy(copy + ((uintptr_t)p - (uintptr_t)page), &v, TRAP_LEN);
    __builtin___clear_cache((char *)copy, (char *)copy + len);

    if (mprotect(copy, len, PROT_READ | PROT_EXEC) != 0)
        patch_failed(diagnostic);
    if (!rl_host_park()) {
#if defined(__linux__)

        munmap(copy, len);
        if (diagnostic >= 0)
            close(diagnostic);
        errno = saved_errno;
        return false;
#else
        patch_failed(diagnostic);
#endif
    }
    if (!rl_host_code_swap(page, copy, len))
        patch_failed(diagnostic);
    __builtin___clear_cache((char *)page, (char *)page + len);
    if (!rl_host_unpark())
        patch_failed(diagnostic);
    if (diagnostic >= 0)
        close(diagnostic);
    errno = saved_errno;
    *out = original;
    return true;
}

#if defined(__linux__)
static const rl_gdbtrap_hooks *g_hooks;
static struct sigaction g_old_trap;

static void pass_on(int sig, siginfo_t *si, void *uc)
{
    if (g_old_trap.sa_flags & SA_SIGINFO && g_old_trap.sa_sigaction)
        g_old_trap.sa_sigaction(sig, si, uc);
    else if (g_old_trap.sa_handler != SIG_DFL && g_old_trap.sa_handler != SIG_IGN)
        g_old_trap.sa_handler(sig);
    else {
        signal(SIGTRAP, SIG_DFL);
        raise(SIGTRAP);
    }
}

#if defined(__x86_64__)

static _Thread_local int t_reinsert;
static _Thread_local uint64_t t_rewatch;
static _Thread_local bool t_rewatch_on;

static _Thread_local uint64_t t_watch_hit;

static void set_tf(ucontext_t *u, bool on)
{
    if (on)
        u->uc_mcontext.gregs[REG_EFL] |= 0x100;
    else
        u->uc_mcontext.gregs[REG_EFL] &= ~(greg_t)0x100;
}

static void on_trap(int sig, siginfo_t *si, void *uc)
{
    ucontext_t *u = uc;
    uint8_t *rip = (uint8_t *)u->uc_mcontext.gregs[REG_RIP];
    if (t_reinsert || t_rewatch_on) {

        if (t_reinsert) {
            g_hooks->break_rearm(t_reinsert);
            t_reinsert = 0;
        }
        if (t_rewatch_on) {
            g_hooks->watch_close(t_rewatch);
            t_rewatch_on = false;
        }
        set_tf(u, false);
        uint64_t hit = t_watch_hit;
        t_watch_hit = 0;
        if (hit)
            g_hooks->watch_hit(hit);
        return;
    }
    int slot = g_hooks->break_at(rip - 1);
    if (slot) {
        u->uc_mcontext.gregs[REG_RIP] = (greg_t)(uintptr_t)(rip - 1);

        rl_ctx *c = (rl_ctx *)(uintptr_t)u->uc_mcontext.gregs[REG_RDI];
        if (g_hooks->break_hit(slot, c)) {
            rl_patch_trap(rip - 1, g_hooks->break_orig(slot));
            t_reinsert = slot;
            set_tf(u, true);
        }
        return;
    }
    pass_on(sig, si, uc);
}

static bool on_watch_fault(const rl_fault *f, void *uc)
{
    uint64_t page;
    bool hit;
    if (!g_hooks->watch_fault(f, &page, &hit))
        return false;

    t_watch_hit = hit ? f->guest_addr : 0;
    t_rewatch = page;
    t_rewatch_on = true;
    set_tf(uc, true);
    return true;
}

#else

#define MAX_STEPS 32

typedef struct step_trap {
    uint32_t *at;
    uint32_t orig;

    uint32_t step;

    bool shared;

    int rearm;

    bool rewatch;
    uint64_t page, hit;
} step_trap;

static step_trap g_steps[MAX_STEPS];
static uint32_t g_step_seq;
static int g_step_lock;

static void step_lock(void)
{
    while (__atomic_exchange_n(&g_step_lock, 1, __ATOMIC_ACQUIRE))
        ;
}

static void step_unlock(void) { __atomic_store_n(&g_step_lock, 0, __ATOMIC_RELEASE); }

static int64_t sext(uint64_t v, unsigned bits) { return (int64_t)(v << (64 - bits)) >> (64 - bits); }

static int successors(uint32_t insn, uint64_t pc, const uint64_t *x, uint64_t out[2])
{
    if ((insn & 0x7c000000u) == 0x14000000u) {
        out[0] = pc + (uint64_t)(sext(insn & 0x3ffffffu, 26) * 4);
        return 1;
    }
    if ((insn & 0xff000010u) == 0x54000000u || (insn & 0x7e000000u) == 0x34000000u) {
        out[0] = pc + 4;
        out[1] = pc + (uint64_t)(sext(insn >> 5 & 0x7ffffu, 19) * 4);
        return 2;
    }
    if ((insn & 0x7e000000u) == 0x36000000u) {
        out[0] = pc + 4;
        out[1] = pc + (uint64_t)(sext(insn >> 5 & 0x3fffu, 14) * 4);
        return 2;
    }
    if ((insn & 0xff9ffc1fu) == 0xd61f0000u || (insn & 0xfffffc1fu) == 0xd65f0000u) {
        unsigned rn = insn >> 5 & 31u;
        out[0] = rn == 31 ? 0 : x[rn];
        return out[0] ? 1 : 0;
    }
    out[0] = pc + 4;
    return 1;
}

static void step_over(uint32_t insn, uint64_t pc, const uint64_t *x, step_trap t)
{
    uint64_t next[2];
    int n = successors(insn, pc, x, next);
    step_lock();
    t.step = ++g_step_seq ? g_step_seq : ++g_step_seq;
    for (int k = 0; k < n; k++) {
        uint32_t *at = (uint32_t *)(uintptr_t)next[k];
        int slot = -1;
        bool shared = false;
        for (int i = 0; i < MAX_STEPS; i++) {
            if (g_steps[i].step && g_steps[i].at == at)
                shared = true;
            if (!g_steps[i].step && slot < 0)
                slot = i;
        }
        shared = shared || g_hooks->break_at((const uint8_t *)at) != 0;
        if (slot < 0)
            break;
        step_trap *s = &g_steps[slot];
        *s = t;
        s->at = at;
        s->shared = shared;
        s->rearm = k == 0 ? t.rearm : 0;
        s->rewatch = k == 0 && t.rewatch;
        s->hit = k == 0 ? t.hit : 0;
        if (!shared) {
            s->orig = *at;
            rl_patch_trap((uint8_t *)at, TRAP_INSN);
        }
    }
    step_unlock();
}

static bool step_done(uint8_t *pc)
{
    bool any = false;
    uint64_t hit = 0;
    step_lock();
    for (int i = 0; i < MAX_STEPS; i++) {
        if (!g_steps[i].step || (uint8_t *)g_steps[i].at != pc)
            continue;
        any = true;
        uint32_t step = g_steps[i].step;
        for (int k = 0; k < MAX_STEPS; k++) {
            step_trap *s = &g_steps[k];
            if (s->step != step)
                continue;
            if (!s->shared)
                rl_patch_trap((uint8_t *)s->at, s->orig);
            if (s->rearm)
                g_hooks->break_rearm(s->rearm);
            if (s->rewatch)
                g_hooks->watch_close(s->page);
            hit = hit ? hit : s->hit;
            s->step = 0;
        }
    }
    step_unlock();
    if (hit)
        g_hooks->watch_hit(hit);
    return any;
}

static void on_trap(int sig, siginfo_t *si, void *uc)
{
    ucontext_t *u = uc;
    uint8_t *pc = (uint8_t *)(uintptr_t)u->uc_mcontext.pc;
    bool stepped = step_done(pc);
    int slot = g_hooks->break_at(pc);
    if (slot) {

        if (g_hooks->break_hit(slot, (rl_ctx *)(uintptr_t)u->uc_mcontext.regs[0])) {
            uint32_t orig = g_hooks->break_orig(slot);
            rl_patch_trap(pc, orig);
            step_over(orig, (uint64_t)(uintptr_t)pc, (const uint64_t *)u->uc_mcontext.regs,
                      (step_trap){ .rearm = slot });
        }
        return;
    }
    if (!stepped)
        pass_on(sig, si, uc);
}

static bool on_watch_fault(const rl_fault *f, void *uc)
{
    uint64_t page;
    bool hit;
    if (!g_hooks->watch_fault(f, &page, &hit))
        return false;

    ucontext_t *u = uc;
    uint32_t *pc = (uint32_t *)(uintptr_t)u->uc_mcontext.pc;
    step_over(*pc, (uint64_t)(uintptr_t)pc, (const uint64_t *)u->uc_mcontext.regs,
              (step_trap){ .rewatch = true, .page = page, .hit = hit ? f->guest_addr : 0 });
    return true;
}

#endif

static bool rl_host_trap_install(const rl_gdbtrap_hooks *hooks)
{
    if (!park_init())
        return false;
    g_hooks = hooks;
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = on_trap;
    sa.sa_flags = SA_SIGINFO | SA_NODEFER;
    sigemptyset(&sa.sa_mask);
    if (sigaction(SIGTRAP, &sa, &g_old_trap))
        return false;
    rl_fault_set_debug_hook(on_watch_fault);
    return true;
}
#else

static bool rl_host_trap_install(const rl_gdbtrap_hooks *hooks)
{
    (void)hooks;
    return false;
}
#endif

#else
#define TRAP_INSN 0u
static bool rl_host_trap_install(const rl_gdbtrap_hooks *hooks)
{
    (void)hooks;
    return false;
}

static bool rl_host_trap_replace(uint8_t *p, uint32_t value, uint32_t *out)
{
    (void)p;
    (void)value;
    *out = 0;
    return true;
}
#endif
#endif
