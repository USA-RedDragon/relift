/**
 * @file fault.c
 * @brief SIGSEGV and SIGBUS handling: host faults inside the reservation are
 * guest faults at si_addr - base (macOS arm64 raises SIGBUS for PROT_NONE).
 */
#include "core.h"
#include "crash.h"
#include "fiber.h"
#include "ws_floor.h"

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(_WIN32)
#include <windows.h>
#else
#include <sys/mman.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <sys/ucontext.h>
#else
#include <ucontext.h>
#endif
#endif

static rl_vm *g_vm;

/**
 * @brief The guest address of a host address inside the space: through the address table's reverse map when the
 * space has one. In its guard slot (a slot nothing was mapped in) the address is known only modulo the slot size, and
 * f->guard_slot says so (GAPS.md: faults in an address table's guard slot, until the shared precise-fault replay).
 */
static uint64_t guest_of(uintptr_t a, rl_fault *f)
{
    bool guard;
    uint64_t g = rl_vm_out(g_vm, (uint64_t)(a - (uintptr_t)g_vm->base), &guard);
    f->guard_slot = guard;
    return g;
}
static rl_fault_hook *g_hook;
static rl_fault_hook *g_hooks[RL_FAULT_HOOKS];
static int g_nhooks;
static _Thread_local rl_fault_catch *t_catch;
#if !defined(_WIN32)
static _Thread_local void *t_altstack;
#endif
static int g_installed;
static rl_fault_debug_hook *g_debug;
/** @brief rl_fault_want_rets: whether the handler fills rl_fault.host_ret and host_fp_ret. */
static bool g_want_rets;

void rl_fault_want_rets(bool on) { __atomic_store_n(&g_want_rets, on, __ATOMIC_RELAXED); }

void rl_fault_set_debug_hook(rl_fault_debug_hook *hook) { __atomic_store_n(&g_debug, hook, __ATOMIC_RELEASE); }

/** @brief Runs the hooks over a guest fault; true when one handled it. */
static bool run_hooks(const rl_fault *f)
{
    if (g_hook && g_hook(f))
        return true;
    int n = __atomic_load_n(&g_nhooks, __ATOMIC_ACQUIRE);
    for (int i = 0; i < n; i++)
        if (g_hooks[i](f))
            return true;
    return false;
}

#if defined(_WIN32)
/** @brief The access of an access violation record: ExceptionInformation[0] is 0 for a read, 1 for a write, 8 for a fetch. */
static int win_access(const EXCEPTION_RECORD *er)
{
    if (er->ExceptionInformation[0] == 0)
        return RL_FAULT_ACCESS_READ;
    if (er->ExceptionInformation[0] == 8)
        return RL_FAULT_ACCESS_EXEC;
    return er->ExceptionInformation[0] == 1 ? RL_FAULT_ACCESS_WRITE : RL_FAULT_ACCESS_UNKNOWN;
}


static LONG CALLBACK handler(EXCEPTION_POINTERS *ep)
{
    EXCEPTION_RECORD *er = ep->ExceptionRecord;
    if ((er->ExceptionCode != EXCEPTION_ACCESS_VIOLATION && er->ExceptionCode != EXCEPTION_IN_PAGE_ERROR) ||
        er->NumberParameters < 2)
        return EXCEPTION_CONTINUE_SEARCH;
    rl_fault f;
    uintptr_t a = (uintptr_t)er->ExceptionInformation[1];
    memset(&f, 0, sizeof f);
    f.sig = (int)er->ExceptionCode;
    f.host_addr = a;
    f.host_pc = (uintptr_t)er->ExceptionAddress;
    f.access = win_access(er);
    if (g_vm && a >= (uintptr_t)g_vm->map_start && a < (uintptr_t)g_vm->map_start + g_vm->map_len) {
        f.in_guest = true;
        f.guest_addr = guest_of(a, &f);
    }
    /* a fetch (an execute violation) from guest memory is a host bug, never a guest access: as on POSIX below */
    if (f.in_guest && f.access != RL_FAULT_ACCESS_EXEC && run_hooks(&f))
        return EXCEPTION_CONTINUE_EXECUTION;
    if (t_catch) {
        rl_fault_catch *c = t_catch;
        t_catch = NULL;
        if (!g_vm)
            f.guest_addr = a;
        c->fault = f;
        RL_FAULT_LONGJMP(c->jb, 1);
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

bool rl_fault_install_identity(void)
{
    if (!g_installed)
        g_installed = AddVectoredExceptionHandler(1, handler) != NULL;
    return g_installed != 0;
}

void rl_fault_thread_init(void)
{
    rl_fiber_thread_init();
}

#else
static uintptr_t host_pc(void *uc)
{
    ucontext_t *u = uc;
    if (!u)
        return 0;
#if defined(__APPLE__) && defined(__aarch64__)
    return (uintptr_t)u->uc_mcontext->__ss.__pc;
#elif defined(__APPLE__) && defined(__x86_64__)
    return (uintptr_t)u->uc_mcontext->__ss.__rip;
#elif defined(__linux__) && defined(__x86_64__)
    return (uintptr_t)u->uc_mcontext.gregs[REG_RIP];
#elif defined(__linux__) && defined(__aarch64__)
    return (uintptr_t)u->uc_mcontext.pc;
#else
    return 0;
#endif
}

#if defined(__aarch64__)
/** @brief An abort's syndrome: class 0x20 or 0x21 is a fetch; 0x24 or 0x25 is data, with bit 6 set for a write. */
static int esr_access(uint64_t esr)
{
    uint64_t ec = esr >> 26 & 0x3f;
    if (ec == 0x20 || ec == 0x21)
        return RL_FAULT_ACCESS_EXEC;
    if (ec != 0x24 && ec != 0x25)
        return RL_FAULT_ACCESS_UNKNOWN;
    return esr >> 6 & 1 ? RL_FAULT_ACCESS_WRITE : RL_FAULT_ACCESS_READ;
}
#endif

#if defined(__x86_64__) && (defined(__APPLE__) || defined(__linux__))
static int x86_access(uint64_t error)
{
    if (error & 16)
        return RL_FAULT_ACCESS_EXEC;
    return error & 2 ? RL_FAULT_ACCESS_WRITE : RL_FAULT_ACCESS_READ;
}
#endif

/**
 * @brief Decode the access from the signal context's x86 page-fault error code or arm64 syndrome.
 */
static int host_access(void *uc)
{
    ucontext_t *u = uc;
    if (!u)
        return RL_FAULT_ACCESS_UNKNOWN;
#if defined(__APPLE__) && defined(__aarch64__)
    return esr_access(u->uc_mcontext->__es.__esr);
#elif defined(__APPLE__) && defined(__x86_64__)
    return x86_access(u->uc_mcontext->__es.__err);
#elif defined(__linux__) && defined(__x86_64__)
    return x86_access((uint64_t)u->uc_mcontext.gregs[REG_ERR]);
#elif defined(__linux__) && defined(__aarch64__)
    const uint8_t *at = u->uc_mcontext.__reserved, *end = at + sizeof u->uc_mcontext.__reserved;
    while (at + 8 <= end) {
        uint32_t magic, size;
        memcpy(&magic, at, 4);
        memcpy(&size, at + 4, 4);
        if (!magic || size < 8 || size > (uint32_t)(end - at))
            break;
        if (magic == 0x45535201u && size >= 16) {
            uint64_t esr;
            memcpy(&esr, at + 8, 8);
            return esr_access(esr);
        }
        at += size;
    }
    return RL_FAULT_ACCESS_UNKNOWN;
#else
    return RL_FAULT_ACCESS_UNKNOWN;
#endif
}

/**
 * @brief The faulting code's return addresses for reports (rl_fault.host_ret, host_fp_ret): its link register or the
 * word at its stack pointer, and the return address its frame pointer saved (the runtime keeps frame pointers).
 */
/**
 * @brief A frame pointer is followed only when it lies a little above the stack pointer (in the stack the thread is
 * on), so a register the code uses for other data is not read as an address.
 */
#define FP_REACH 65536u

static void host_rets(void *uc, rl_fault *f)
{
    ucontext_t *u = uc;
    if (!u || !__atomic_load_n(&g_want_rets, __ATOMIC_RELAXED))
        return;
#if defined(__linux__) && defined(__x86_64__)
    uintptr_t sp = (uintptr_t)u->uc_mcontext.gregs[REG_RSP], fp = (uintptr_t)u->uc_mcontext.gregs[REG_RBP];
    f->host_ret = sp ? *(const uintptr_t *)sp : 0;
#elif defined(__linux__) && defined(__aarch64__)
    uintptr_t sp = (uintptr_t)u->uc_mcontext.sp, fp = (uintptr_t)u->uc_mcontext.regs[29];
    f->host_ret = (uintptr_t)u->uc_mcontext.regs[30];
#else
    uintptr_t sp = 0, fp = 0;
#endif
    if (sp && fp > sp && fp - sp < FP_REACH && !(fp & 7))
        f->host_fp_ret = ((const uintptr_t *)fp)[1];
}

static void handler(int sig, siginfo_t *si, void *uc)
{
    rl_fault f;
    uintptr_t a = (uintptr_t)si->si_addr;
    memset(&f, 0, sizeof f);
    f.sig = sig;
    f.host_addr = a;
    f.host_pc = host_pc(uc);
    f.access = host_access(uc);
    host_rets(uc, &f);
    f.host_ctx = uc;
    if (g_vm && a >= (uintptr_t)g_vm->map_start && a < (uintptr_t)g_vm->map_start + g_vm->map_len) {
        f.in_guest = true;
        f.guest_addr = guest_of(a, &f);
    }
    /* Guest memory is never executed (the code is lifted): a fetch from it is a host bug, which no hook may take for a
     * guest access and retry forever. */
    if (f.in_guest && f.host_pc && f.host_pc == a)
        f.access = RL_FAULT_ACCESS_EXEC;
    bool fetch = f.access == RL_FAULT_ACCESS_EXEC;
    rl_fault_debug_hook *dbg = __atomic_load_n(&g_debug, __ATOMIC_ACQUIRE);
    if (f.in_guest && !fetch && dbg && dbg(&f, uc))
        return;
    if (f.in_guest && !fetch && run_hooks(&f))
        return;
    if (f.in_guest && rl_cw_self_written()) {
        rl_crash_signal_kind(sig, si, uc, "self-written code");
        _exit(RL_EXIT_SELF_WRITE);
    }
    if (t_catch) {
        rl_fault_catch *c = t_catch;
        t_catch = NULL;
        c->fault = f;
        RL_FAULT_LONGJMP(c->jb, 1);
    }
    rl_crash_signal(sig, si, uc);
    signal(sig, SIG_DFL);
}

void rl_fault_thread_init(void)
{
    if (t_altstack)
        return;
    size_t sz = 64 * 1024;
    void *p = mmap(NULL, sz, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (p == MAP_FAILED)
        return;
    stack_t ss;
    memset(&ss, 0, sizeof ss);
    ss.ss_sp = p;
    ss.ss_size = sz;
    if (sigaltstack(&ss, NULL) == 0)
        t_altstack = p;
    else
        munmap(p, sz);
}

#endif

#if !defined(_WIN32) && !defined(__wasi__)
static void *capture_thread(void) { return rl_thread_current(); }
#endif

static void crash_extra(char *buf, size_t n)
{
    struct rl_thread *t = NULL;
#if !defined(_WIN32) && !defined(__wasi__)
    t = rl_crash_report_thread();
#endif
    if (!t)
        t = rl_thread_current();
    const rl_cpu_desc *cpu = t && t->ctx ? rl_ctx_cpu(t->ctx) : NULL;
    buf[0] = 0;
    if (!t || !t->ctx || !cpu || !cpu->describe)
        return;
    int w = snprintf(buf, n, "guest thread at its last call boundary: ");
    if (w > 0 && (size_t)w < n)
        cpu->describe(t->ctx, buf + w, n - (size_t)w);
    size_t used = strlen(buf);
    if (used < n)
        rl_cw_crash_note(buf + used, n - used);
}

uint32_t rl_fault_find_word(uint64_t value, uint64_t *out, uint32_t cap)
{
    rl_vm *vm = g_vm;
    uint32_t n = 0;
    if (!vm)
        return 0;
    for (uint32_t i = 0; i < vm->count; i++) {
        rl_vm_block b = vm->blocks[i];
        if (!(b.perm & RL_VM_R))
            continue;
        const uint64_t *w = (const uint64_t *)(void *)(vm->base + b.addr);
        for (uint64_t k = 0; k < b.size / 8; k++)
            if (w[k] == value) {
                if (n < cap)
                    out[n] = b.addr + 8 * k;
                n++;
            }
    }
    return n;
}

void rl_fault_log_word_sites(const char *what, uint64_t value)
{
    uint64_t at[16];
    uint32_t n = rl_fault_find_word(value, at, 16);
    rl_log(RL_LOG_WARN, "fault", "%s 0x%llx sits at %u aligned guest addresses%s", what, (unsigned long long)value, n,
           n ? ", with the words around it:" : "");
    for (uint32_t i = 0; i < n && i < 16; i++) {
        const uint64_t *w = (const uint64_t *)(void *)(g_vm->base + at[i]);
        rl_vm_block b = rl_vm_query(g_vm, at[i] - 16);
        bool before = b.size && (b.perm & RL_VM_R) && b.addr + b.size >= at[i];
        b = rl_vm_query(g_vm, at[i] + 16);
        bool after = b.size && (b.perm & RL_VM_R) && b.addr <= at[i] + 16;
        rl_log(RL_LOG_WARN, "fault", "  0x%llx: %016llx %016llx [%016llx] %016llx %016llx", (unsigned long long)at[i],
               before ? (unsigned long long)w[-2] : 0ull, before ? (unsigned long long)w[-1] : 0ull,
               (unsigned long long)w[0], after ? (unsigned long long)w[1] : 0ull, after ? (unsigned long long)w[2] : 0ull);
    }
}

void rl_fault_install(rl_vm *vm)
{
    g_vm = vm;
    rl_crash_set_space(vm->base, (uintptr_t)vm->map_start, vm->map_len);
    rl_crash_set_extra(crash_extra);
#if !defined(_WIN32) && !defined(__wasi__)
    rl_crash_set_thread_capture(capture_thread);
#endif
    rl_report_prepare();
    rl_crash_install();
    rl_ws_floor_start();
    rl_fault_thread_init();
    if (g_installed)
        return;
#if defined(_WIN32)
    AddVectoredExceptionHandler(1, handler);
    g_installed = 1;
#else
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = handler;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_NODEFER;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGSEGV, &sa, NULL);
    sigaction(SIGBUS, &sa, NULL);
    g_installed = 1;
#endif
}

rl_fault_catch *rl_fault_arm(rl_fault_catch *c)
{
    rl_fault_catch *prev = t_catch;
    memset(&c->fault, 0, sizeof c->fault);
    t_catch = c;
    return prev;
}

void rl_fault_disarm(rl_fault_catch *prev)
{
    t_catch = prev;
}

void rl_fault_set_hook(rl_fault_hook *hook)
{
    g_hook = hook;
}

bool rl_fault_add_hook(rl_fault_hook *hook)
{
    int n = g_nhooks;
    for (int i = 0; i < n; i++)
        if (g_hooks[i] == hook)
            return true;
    if (n == RL_FAULT_HOOKS)
        return false;
    g_hooks[n] = hook;
    __atomic_store_n(&g_nhooks, n + 1, __ATOMIC_RELEASE);
    return true;
}

bool rl_fault_installed(void) { return g_installed != 0; }