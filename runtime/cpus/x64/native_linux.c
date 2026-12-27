/**
 * @file native_linux.c
 * @brief Linux x86-64 transitions through paired signal returns.
 *
 * The first UD2 saves the host continuation and enters the guest via sigreturn.
 * The second returns to that continuation before any service runs. Neither transition
 * spills to the guest stack. XSAVE exchanges SIMD state around the gate. The
 * planner excludes x87 instructions, so x87 state stays in the guest context.
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "core.h"
#include <relift/x64/native.h>

int rl_x64_native_leaf(rl_ctx *c, uint8_t *mem, uint64_t target,
                       bool (*write_slot)(uint64_t, const void *, size_t))
{
    uint64_t ra = c->pc, sp = c->r[4];
    rl_fn fn = rl_find(c, target);
    if (!fn || sp < 8 || c->pend.kind != RL_PEND_NONE || !write_slot(sp - 8, &ra, sizeof ra))
        return -1;
    c->r[4] = sp - 8;
    c->pc = target;
    uint64_t to = fn(c, mem);
    if (to == RL_PENDING && c->pend.kind != RL_PEND_NONE)
        return RL_PENDING;
    if (to != ra || c->r[4] != sp || c->pend.kind != RL_PEND_NONE)
        return -1;
    c->pc = ra;
    return RL_OK;
}

#if defined(RL_NATIVE_EXEC) && !defined(RL_NO_NATIVE_EXEC) && defined(__linux__) && defined(__x86_64__) && !defined(__ILP32__)
#include <asm/prctl.h>
#include <cpuid.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <fcntl.h>
#include <link.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#ifndef PR_SET_SYSCALL_USER_DISPATCH
#define PR_SET_SYSCALL_USER_DISPATCH 59
#endif
#include <sys/syscall.h>
#include <ucontext.h>
#include <unistd.h>

typedef struct {
    uintptr_t image;
    size_t size;
    off_t offset;
} native_view;

/** @brief Visit only the main executable, whose file is available through /proc/self/exe. */
static int find_image(struct dl_phdr_info *info, size_t length, void *arg)
{
    (void)length;
    native_view *view = arg;
    for (unsigned i = 0; i < info->dlpi_phnum; ++i) {
        const Elf64_Phdr *ph = info->dlpi_phdr + i;
        if (ph->p_type != PT_LOAD || ph->p_flags != PF_R || ph->p_filesz < view->size)
            continue;
        uintptr_t start = info->dlpi_addr + ph->p_vaddr;
        if (view->image < start || view->image - start > ph->p_filesz - view->size)
            continue;
        view->offset = (off_t)(ph->p_offset + (view->image - start));
        break;
    }
    return 1;
}

int rl_x64_native_view(uint64_t addr, const uint8_t *image, size_t size)
{
    native_view view = {(uintptr_t)image, size, -1};
    if (!addr || !size || addr > UINTPTR_MAX - size || ((addr | view.image | size) & 4095) ||
        sysconf(_SC_PAGESIZE) != 4096)
        return -1;
    dl_iterate_phdr(find_image, &view);
    if (view.offset < 0 || (view.offset & 4095))
        return -1;
    int fd = open("/proc/self/exe", O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return -1;
    void *target = (void *)(uintptr_t)addr;
    void *mapped = mmap(target, size, PROT_READ | PROT_EXEC, MAP_PRIVATE | MAP_FIXED_NOREPLACE, fd, view.offset);
    close(fd);
    if (mapped == MAP_FAILED)
        return -1;
    if (mapped == target && !memcmp(mapped, image, size))
        return 0;
    munmap(mapped, size);
    return -1;
}
static const int registers[] = {
    REG_RAX, REG_RCX, REG_RDX, REG_RBX, REG_RSP, REG_RBP, REG_RSI, REG_RDI,
    REG_R8, REG_R9, REG_R10, REG_R11, REG_R12, REG_R13, REG_R14, REG_R15,
};

typedef struct {
    gregset_t host;
    sigset_t host_mask;
    sigset_t guest_mask;
    rl_ctx *ctx;
    uintptr_t gate;
    volatile sig_atomic_t running;
    volatile sig_atomic_t missed;
} native_frame;

static _Thread_local native_frame *active;
static _Thread_local volatile unsigned char selector;
static atomic_flag busy = ATOMIC_FLAG_INIT;
static struct sigaction previous, previous_sys;

/** @brief x86-64 kernel sigaction layout: use our own sigreturn PC, not a libc address range. */
typedef struct {
    void (*handler)(int, siginfo_t *, void *);
    unsigned long flags;
    void (*restorer)(void);
    unsigned long mask;
} native_action;

extern void native_restorer(void);
extern const unsigned char native_restored[];
__asm__(".pushsection .text\n"
        "native_restorer: mov $15,%eax; syscall\n"
        "native_restored: ud2\n"
        ".popsection");
static _Alignas(64) uint8_t alternate[65536];

/** @brief Require the Linux signal ABI and OS-managed x87/SSE state before entering code. */
static unsigned state_mask(void)
{
    unsigned a, b, c, d;
    if (syscall(SYS_arch_prctl, ARCH_GET_CPUID, 0UL) != 1 || !__get_cpuid(1, &a, &b, &c, &d) ||
        !(c & bit_XSAVE) || !(c & bit_OSXSAVE) || !(d & bit_SSE2))
        return 0;
    __asm__ volatile("xgetbv" : "=a"(a), "=d"(d) : "c"(0));
    return (a & 3) == 3 ? a & 7 : 0;
}

/** @brief Only arithmetic flags and DF change in the admitted instruction set. RF on #UD is synthetic. */
static void capture(rl_ctx *c, const greg_t *g)
{
    for (unsigned i = 0; i < 16; ++i)
        c->r[i] = (uint64_t)g[registers[i]];
    c->pc = (uint64_t)g[REG_RIP];
    unsigned flags = (unsigned)g[REG_EFL];
    c->cf = flags & 1;
    c->pf = flags >> 2 & 1;
    c->af = flags >> 4 & 1;
    c->zf = flags >> 6 & 1;
    c->sf = flags >> 7 & 1;
    c->df = flags >> 10 & 1;
    c->of = flags >> 11 & 1;
}

static void redirect(int sig, siginfo_t *info, void *context)
{
    native_frame *f = active;
    ucontext_t *uc = context;
    greg_t *g = uc->uc_mcontext.gregs;
    if (f && ((sig == SIGILL && info->si_code == ILL_ILLOPN) || (sig == SIGSYS && f->running))) {
        if (f->running) {
            selector = 0;
            f->missed = sig == SIGSYS;
            capture(f->ctx, g);
            for (int i = 0; i <= REG_EFL; ++i)
                g[i] = f->host[i];
            uc->uc_sigmask = f->host_mask;
            f->running = 0;
            return;
        }
        if ((uintptr_t)g[REG_RIP] == f->gate) {
            for (int i = 0; i <= REG_EFL; ++i)
                f->host[i] = g[i];
            f->host[REG_RIP] += 2;
            f->host[REG_EFL] &= ~0x10000;
            for (unsigned i = 0; i < 16; ++i)
                g[registers[i]] = (greg_t)f->ctx->r[i];
            g[REG_RIP] = (greg_t)f->ctx->pc;
            g[REG_EFL] = (greg_t)rl_x64_rflags(f->ctx);
            uc->uc_sigmask = f->guest_mask;
            f->running = 1;
            selector = 1;
            return;
        }
    }
    const struct sigaction *prior = sig == SIGSYS ? &previous_sys : &previous;
    if (prior->sa_handler == SIG_DFL) {
        sigaction(sig, prior, NULL);
        raise(sig);
    } else if (prior->sa_handler != SIG_IGN) {
        if (prior->sa_flags & SA_SIGINFO)
            prior->sa_sigaction(sig, info, context);
        else
            prior->sa_handler(sig);
    }
}

/** @brief Protect host FP state even if a service changes rounding modes or sticky bits. */
static int service(unsigned mask, rl_ctx *c, uint8_t *mem, uint64_t arg, int (*dispatch)(rl_ctx *, uint8_t *, uint64_t))
{
    _Alignas(64) uint8_t state[832] = {0};
    __asm__ volatile("xsave64 %0" : "+m"(state) : "a"(mask), "d"(0));
    int result = dispatch(c, mem, arg);
    __asm__ volatile("xrstor64 %0" : : "m"(state), "a"(mask), "d"(0) : "memory");
    return result;
}

/** @brief Borrow signal facilities only for the native interval, never for a service call. */
static int enter(native_frame *f, unsigned mask)
{
    _Alignas(64) uint8_t host[832] = {0}, vector[832] = {0};
    rl_ctx *c = f->ctx;
    mask &= 6;
    __asm__ volatile("fxsave64 %0" : "+m"(host));
    uint32_t allowed;
    memcpy(&allowed, host + 28, 4);
    if (c->mxcsr & ~(allowed ? allowed : 0xffbfu))
        return -1;
    memcpy(vector + 24, &c->mxcsr, 4);
    memcpy(vector + 160, c->xmm, 256);
    vector[512] = (uint8_t)mask;
    if (mask & 4)
        memcpy(vector + 576, c->ymmh, 256);
    if (sigprocmask(SIG_SETMASK, NULL, &f->host_mask) || sigismember(&f->host_mask, SIGILL) ||
        sigismember(&f->host_mask, SIGSYS))
        return -1;
    const unsigned long restorer = 0x04000000;
    native_action action = {redirect, SA_SIGINFO | SA_ONSTACK | restorer, native_restorer, ~0UL};
    if (sigaction(SIGILL, NULL, &previous) || sigaction(SIGSYS, NULL, &previous_sys))
        return -1;
    stack_t old, stack = {.ss_sp = alternate, .ss_size = sizeof(alternate)};
    if (sigaltstack(&stack, &old))
        return -1;
    int result = -1;
    if (syscall(SYS_rt_sigaction, SIGILL, &action, NULL, 8UL))
        goto stack_out;
    if (syscall(SYS_rt_sigaction, SIGSYS, &action, NULL, 8UL))
        goto ill_out;
    if (!prctl(PR_SET_SYSCALL_USER_DISPATCH, 1UL, (uintptr_t)native_restored, 1UL, &selector)) {
        active = f;
        __asm__ volatile("leaq 1f(%%rip), %%rcx; movq %%rcx, %0; "
                         "xsave64 %1; xrstor64 %2; 1: ud2; xsave64 %2; xrstor64 %1"
                         : "=m"(f->gate), "+m"(host), "+m"(vector)
                         : "a"(mask), "d"(0)
                         : "rcx", "memory");
        active = NULL;
        if (!prctl(PR_SET_SYSCALL_USER_DISPATCH, 0UL, 0UL, 0UL, 0UL) && !f->missed) {
            memcpy(&c->mxcsr, vector + 24, 4);
            memcpy(c->xmm, vector + 160, 256);
            if (mask & 4)
                memcpy(c->ymmh, vector + 576, 256);
            result = 0;
        }
    }
    if (sigaction(SIGSYS, &previous_sys, NULL))
        result = -1;
ill_out:
    if (sigaction(SIGILL, &previous, NULL))
        result = -1;
stack_out:
    return sigaltstack(&old, NULL) ? -1 : result;
}

static int execute(native_frame *f, unsigned mask, uint8_t *mem, const rl_x64_native_site *sites, size_t count,
                   int (*dispatch)(rl_ctx *, uint8_t *, uint64_t))
{
    rl_ctx *c = f->ctx;
    const char *option = getenv("RELIFT_X64_NATIVE_TRACE");
    int trace = option && !strcmp(option, "1");
    for (;;) {
        if (!c->pc || c->tf || c->rf || c->ac || c->nt || c->iopl || atomic_flag_test_and_set(&busy))
            return -1;
        int status = enter(f, mask);
        atomic_flag_clear(&busy);
        if (status)
            return -1;
        size_t lo = 0, hi = count;
        while (lo < hi) {
            size_t mid = lo + (hi - lo) / 2;
            if (sites[mid].pc < c->pc)
                lo = mid + 1;
            else
                hi = mid;
        }
        if (lo == count || sites[lo].pc != c->pc)
            return -1;
        const rl_x64_native_site *site = &sites[lo];
        c->pc = site->next;
        if (!site->arg) {
            c->r[1] = c->pc;
            c->r[11] = rl_x64_rflags(c);
        }
        if (trace)
            fputs("native-x64: boundary\n", stderr);
        int result = service(mask, c, mem, site->arg, dispatch);
        if (result)
            return result;
        if (c->pc != site->next || lo + 1 == count)
            return -1;
    }
}

int rl_x64_native_run(rl_ctx *c, uint8_t *mem, const rl_x64_native_site *sites, size_t count,
                      int (*dispatch)(rl_ctx *, uint8_t *, uint64_t))
{
    unsigned mask = state_mask();
    native_frame frame = {.ctx = c};
    if (!mask || !c || !sites || !count || !dispatch)
        return -1;
    for (size_t i = 0; i < count; ++i) {
        const uint8_t *pc = (const uint8_t *)(uintptr_t)sites[i].pc;
        if (!pc || sites[i].next <= sites[i].pc || sites[i].next - sites[i].pc < 2 ||
            (i && sites[i].pc < sites[i - 1].next) || pc[0] != 0x0f || pc[1] != 0x0b)
            return -1;
    }
    sigfillset(&frame.guest_mask);
    sigdelset(&frame.guest_mask, SIGILL);
    sigdelset(&frame.guest_mask, SIGSYS);
    sigdelset(&frame.guest_mask, SIGSEGV);
    sigdelset(&frame.guest_mask, SIGBUS);
    sigdelset(&frame.guest_mask, SIGFPE);
    return execute(&frame, mask, mem, sites, count, dispatch);
}
#elif !defined(RL_NO_NATIVE_EXEC)
int rl_x64_native_run(rl_ctx *c, uint8_t *mem, const rl_x64_native_site *sites, size_t count,
                      int (*dispatch)(rl_ctx *, uint8_t *, uint64_t))
{
    (void)c;
    (void)mem;
    (void)sites;
    (void)count;
    (void)dispatch;
    return -1;
}
#endif
