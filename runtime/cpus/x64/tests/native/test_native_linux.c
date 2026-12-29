/** @file Linux x86-64 native transition test. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "runner.h"

#if defined(__linux__) && defined(__x86_64__) && !defined(__ILP32__)
#include <relift/x64/native.h>

#include <assert.h>
#include <asm/prctl.h>
#include <asm/hwcap2.h>
#include <sys/auxv.h>
#include <cpuid.h>
#include <sys/prctl.h>
#ifndef PR_SET_SYSCALL_USER_DISPATCH
#define PR_SET_SYSCALL_USER_DISPATCH 59
#endif
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/syscall.h>
#include <unistd.h>

extern const uint8_t start[], first[], resume[], last[], end[], missed[], after_miss[];
__asm__(".pushsection .text\n"
        "missed: syscall\n"
        "after_miss: ud2\n"
        "start: movq %rax, (%rsp)\n"
        "paddq %xmm5, %xmm5; cvtss2si %xmm7, %r10d\n"
        "first: ud2; .fill 4,1,0x90\n"
        "resume: adcq $0, %r14; cld; paddq %xmm5, %xmm5\n"
        "last: ud2\n"
        "end: nop\n"
        ".popsection");

extern const uint8_t again[], step[], finished[], done[];
__asm__(".pushsection .text\n"
        "again: ud2\n"
        "step: dec %r15; jnz again\n"
        "finished: ud2\n"
        "done: nop\n"
        ".popsection");

static int repeat(rl_ctx *c, uint8_t *mem, uint64_t arg)
{
    assert(!mem);
    if (arg == 1) {
        ++c->r[0];
        return 0;
    }
    assert(arg == 2 && c->r[0] == 5 && c->r[15] == 0);
    return 41;
}

extern const uint8_t vector_entry[], vector_exit[], vector_end[];
__asm__(".pushsection .text\n"
        "vector_entry: vperm2f128 $1, %ymm6, %ymm6, %ymm5; vxorps %ymm6,%ymm6,%ymm6\n"
        "vector_exit: ud2\n"
        "vector_end: nop\n"
        ".popsection");

static int vector_result(rl_ctx *c, uint8_t *mem, uint64_t arg)
{
    assert(!mem && arg == 1 && c->xmm[5] == 88 && c->ymmh[5] == 77);
    assert(!c->xmm[6] && !c->ymmh[6]);
    return 43;
}

static void *callback(void *arg)
{
    uint64_t local[17];
    rl_ctx loop = {.pc = (uintptr_t)again, .r[4] = (uintptr_t)&local[16], .r[15] = 5};
    const rl_x64_native_site repeated[] = {{(uintptr_t)again, (uintptr_t)step, 1},
                                           {(uintptr_t)finished, (uintptr_t)done, 2}};
    assert(rl_x64_native_run(&loop, NULL, repeated, 2, repeat) == 41);
    return arg;
}

static uint64_t stack[17];
static unsigned calls;
static uint32_t host_mxcsr;
static uint16_t host_fcw;
static uint8_t host_stack[65536];
static volatile sig_atomic_t forwarded;

static void prior(int sig)
{
    forwarded = sig == SIGILL;
}

static unsigned watch_calls;

static bool image_watch(void (*wake)(void *), void *arg)
{
    sigset_t mask;
    assert(!sigprocmask(SIG_SETMASK, NULL, &mask) && sigismember(&mask, SIGURG));
    assert((wake != NULL) == (arg != NULL));
    ++watch_calls;
    if (wake) {
        forwarded = 0;
        assert(!raise(SIGILL) && forwarded);
        if (watch_calls == 3)
            wake(arg);
        return watch_calls == 1;
    }
    return false;
}

static void image_ownership(void)
{
    unsigned long original[4], restored[4], bare[4] = {0, 0, 0, 1};
    struct sigaction old, conflict = {.sa_handler = prior};
    sigset_t mask, saved;
    sigemptyset(&mask);
    sigaddset(&mask, SIGURG);
    assert(!sigprocmask(SIG_UNBLOCK, &mask, &saved));
    assert(!syscall(SYS_rt_sigaction, SIGTRAP, bare, original, 8UL));
    assert(!sigaction(SIGURG, &conflict, &old));
    rl_ctx c = {.pc = (uintptr_t)first, .r[4] = (uintptr_t)&stack[16], .mxcsr = 0x1f80, .fcw = 0x37f, .ftw = 0xffff};
    rl_x64_image_stop stop = {.watch = image_watch};
    assert(rl_x64_native_image(&c, &stop) == -1 && !watch_calls);
    assert(!sigprocmask(SIG_SETMASK, NULL, &mask) && !sigismember(&mask, SIGURG));
    assert(!syscall(SYS_rt_sigaction, SIGTRAP, NULL, restored, 8UL));
    assert(!memcmp(restored, bare, sizeof bare));
    assert(!sigaction(SIGURG, &old, NULL));
    sigemptyset(&mask);
    sigaddset(&mask, SIGSYS);
    assert(!sigprocmask(SIG_BLOCK, &mask, NULL));
    assert(rl_x64_native_image(&c, &stop) == -1 && !watch_calls);
    sigset_t blocked;
    assert(!sigprocmask(SIG_UNBLOCK, &mask, &blocked));
    assert(sigismember(&blocked, SIGSYS) && !sigismember(&blocked, SIGURG));
    assert(!rl_x64_native_image(&c, &stop) && stop.event == RL_X64_IMAGE_INTERRUPT && watch_calls == 2);
    assert(!rl_x64_native_image(&c, &stop) && stop.event == RL_X64_IMAGE_INTERRUPT && watch_calls == 4);
    assert(!rl_x64_native_image(&c, &stop) && stop.signal_number == SIGILL && watch_calls == 6);
    assert(!sigprocmask(SIG_SETMASK, NULL, &mask) && !sigismember(&mask, SIGURG));
    assert(!syscall(SYS_rt_sigaction, SIGTRAP, original, restored, 8UL));
    assert(!memcmp(restored, bare, sizeof bare));
    assert(!sigprocmask(SIG_SETMASK, &saved, NULL));
    forwarded = 0;
}

static int dispatch(rl_ctx *c, uint8_t *mem, uint64_t arg)
{
    stack_t ss;
    sigset_t mask;
    unsigned long flags;
    __asm__ volatile("pushfq; popq %0" : "=r"(flags));
    assert(!(flags & 0x400));
    assert(sigaltstack(NULL, &ss) == 0 && !(ss.ss_flags & SS_ONSTACK));
    assert(ss.ss_sp == host_stack);
    assert(!raise(SIGILL) && forwarded);
    assert(sigprocmask(SIG_SETMASK, NULL, &mask) == 0 && !sigismember(&mask, SIGILL));
    assert(!mem && c->r[4] == (uintptr_t)&stack[16]);
    assert(c->mxcsr == 0x3fa0 && c->fcw == 0x77f && c->ymmh[6] == 88 && c->st[7] == 99);
    assert(c->xmm[5] == (calls ? 246 : 154));
    c->xmm[5] = 123;
    uint32_t mxcsr;
    uint16_t fcw;
    __asm__ volatile("stmxcsr %0; fnstcw %1" : "=m"(mxcsr), "=m"(fcw));
    assert(mxcsr == host_mxcsr && fcw == host_fcw);
    if (!calls++) {
        assert(callback(c) == c);
        pthread_t thread;
        void *result;
        assert(!pthread_create(&thread, NULL, callback, c));
        assert(!pthread_join(thread, &result) && result == c);
        assert(arg == 0x1234567887654321 && c->pc == (uintptr_t)resume);
        assert(stack[16] == 0xfeed000000000000);
        for (unsigned i = 0; i < 16; ++i)
            if (i != 4) {
                assert(c->r[i] == (i == 10 ? 1 : 0xfeed000000000000 + i));
                c->r[i] = 0xbad0000000000000 + i;
            }
        assert(rl_x64_rflags(c) == 0xed6);
        c->cf = 1;
        __asm__ volatile("ldmxcsr %0; fldcw %1" : : "m"(c->mxcsr), "m"(c->fcw));
        return 0;
    }
    assert(!arg && c->pc == (uintptr_t)end && c->r[1] == c->pc);
    assert(c->r[11] == rl_x64_rflags(c) && c->r[11] == 0x286);
    for (unsigned i = 0; i < 16; ++i)
        if (i != 1 && i != 4 && i != 11)
            assert(c->r[i] == 0xbad0000000000000 + i + (i == 14));
    __asm__ volatile("ldmxcsr %0; fldcw %1" : : "m"(c->mxcsr), "m"(c->fcw));
    return 37;
}

extern const uint8_t mixed_first[], mixed_second[], mixed_exit[], mixed_end[];
__asm__(".pushsection .text\n"
        "mixed_first: ud2; .fill 3,1,0xcc\n"
        "mixed_second: ud2; .fill 3,1,0xcc\n"
        "mixed_exit: ud2\n"
        "mixed_end: nop\n"
        ".popsection");

static uint8_t slot[16];

static bool store_slot(uint64_t addr, const void *src, size_t len)
{
    if (addr != 8 || len != 8)
        return false;
    memcpy(slot + addr, src, len);
    return true;
}

static uint64_t double_arg(rl_ctx *c, uint8_t *mem)
{
    c->r[7] = (uint32_t)(c->r[7] + c->r[7]);
    c->r[4] += 8;
    return rl_ld64(mem, c->r[4] - 8);
}

static int mixed_call(rl_ctx *c, uint8_t *mem, uint64_t arg)
{
    return arg == 2 ? 42 : rl_x64_native_leaf(c, mem, arg, store_slot);
}

static void mixed_parity(void)
{
    const rl_x64_native_site sites[] = {{(uintptr_t)mixed_first, (uintptr_t)mixed_second, 1},
                                        {(uintptr_t)mixed_second, (uintptr_t)mixed_exit, 1},
                                        {(uintptr_t)mixed_exit, (uintptr_t)mixed_end, 2}};
    rl_fn table[] = {double_arg};
    rl_ctx c = {.pc = sites[0].pc, .disp_lo = 1, .disp_count = 1, .disp_table = table,
                .r[4] = 16, .r[7] = 19, .cf = 1, .of = 1, .xmm[3] = 91, .mxcsr = 0x1f80};
    rl_ctx reference = c;
    uint8_t expected[16] = {0};
    for (unsigned i = 0; i < 2; i++) {
        reference.r[4] -= 8;
        rl_st64(expected, reference.r[4], sites[i].next);
        reference.pc = double_arg(&reference, expected);
        assert(reference.pc == sites[i + 1].pc);
    }
    reference.pc = sites[2].next;
    assert(rl_x64_native_run(&c, slot, sites, 3, mixed_call) == 42);
    assert(!memcmp(slot, expected, sizeof slot));
    assert(!memcmp(&c, &reference, sizeof c));
}

TEST(x64_native_transition)
{
    unsigned a, b, ecx, d;
    if (syscall(SYS_arch_prctl, ARCH_GET_CPUID, 0UL) != 1) {
        t_skip("Linux ARCH_GET_CPUID unavailable");
        return;
    }
    if (!__get_cpuid(1, &a, &b, &ecx, &d) || !(ecx & bit_OSXSAVE)) {
        t_skip("OS-managed XSAVE unavailable");
        return;
    }
    unsigned char allow = 0;
    if (prctl(PR_SET_SYSCALL_USER_DISPATCH, 1UL, 0UL, 0UL, &allow)) {
        t_skip("Linux Syscall User Dispatch unavailable");
        return;
    }
    assert(!prctl(PR_SET_SYSCALL_USER_DISPATCH, 0UL, 0UL, 0UL, 0UL));
    mixed_parity();
    rl_ctx c = {.pc = (uintptr_t)start, .pf = 1, .af = 1, .zf = 1, .sf = 1, .df = 1, .of = 1, .if_ = 1,
                .mxcsr = 0x3f80, .fcw = 0x77f, .xmm[5] = 77, .xmm[7] = 0x3fc00000, .ymmh[6] = 88, .st[7] = 99};
    for (unsigned i = 0; i < 16; ++i)
        c.r[i] = 0xfeed000000000000 + i;
    c.r[4] = (uintptr_t)&stack[16];
    memset(stack, 0xa5, sizeof(stack));
    const rl_x64_native_site sites[] = {{(uintptr_t)first, (uintptr_t)resume, 0x1234567887654321},
                                        {(uintptr_t)last, (uintptr_t)end, 0}};
    rl_ctx invalid = c;
    invalid.mxcsr = 0x10000;
    assert(rl_x64_native_run(&invalid, NULL, sites, 2, dispatch) == -1 && !calls);
    if (ecx & bit_AVX) {
        __asm__ volatile("xgetbv" : "=a"(a), "=d"(d) : "c"(0));
        if ((a & 6) == 6) {
            rl_ctx vector = c;
            vector.pc = (uintptr_t)vector_entry;
            vector.xmm[6] = 77;
            const rl_x64_native_site stop = {(uintptr_t)vector_exit, (uintptr_t)vector_end, 1};
            assert(rl_x64_native_run(&vector, NULL, &stop, 1, vector_result) == 43);
            puts("native x64: AVX high halves and VEX zeroing passed");
        }
    }
    sigset_t blocked, original;
    sigemptyset(&blocked);
    sigaddset(&blocked, SIGILL);
    assert(!sigprocmask(SIG_BLOCK, &blocked, &original));
    assert(rl_x64_native_run(&c, NULL, sites, 2, dispatch) == -1);
    assert(!calls && stack[16] == 0xa5a5a5a5a5a5a5a5);
    assert(!sigprocmask(SIG_SETMASK, &original, NULL));
    sigemptyset(&blocked);
    sigaddset(&blocked, SIGSYS);
    assert(!sigprocmask(SIG_BLOCK, &blocked, &original));
    assert(rl_x64_native_run(&c, NULL, sites, 2, dispatch) == -1);
    assert(!sigprocmask(SIG_SETMASK, &original, NULL));
    assert(!calls && stack[16] == 0xa5a5a5a5a5a5a5a5);
    const rl_x64_native_site unpatched = {(uintptr_t)start, (uintptr_t)first, 0};
    assert(rl_x64_native_run(&c, NULL, &unpatched, 1, dispatch) == -1);
    assert(!calls && stack[16] == 0xa5a5a5a5a5a5a5a5);
    if (!syscall(SYS_arch_prctl, ARCH_SET_CPUID, 0UL)) {
        int rc = rl_x64_native_run(&c, NULL, sites, 2, dispatch);
        assert(!syscall(SYS_arch_prctl, ARCH_SET_CPUID, 1UL));
        assert(rc == -1 && !calls && stack[16] == 0xa5a5a5a5a5a5a5a5);
        puts("native x64: disabled CPUID refused");
    }
    struct sigaction host = {.sa_handler = prior}, saved, restored;
    stack_t ss = {.ss_sp = host_stack, .ss_size = sizeof(host_stack)}, old;
    assert(!sigaction(SIGILL, &host, &saved) && !sigaltstack(&ss, &old));
    if ((ecx & bit_AVX) && (a & 7) == 7 && (getauxval(AT_HWCAP2) & HWCAP2_FSGSBASE))
        image_ownership();
    int pipefd[2];
    assert(!pipe(pipefd));
    rl_ctx attempt = c;
    attempt.pc = (uintptr_t)missed;
    attempt.r[0] = SYS_write;
    attempt.r[7] = pipefd[1];
    attempt.r[6] = (uintptr_t)"!";
    attempt.r[2] = 1;
    assert(rl_x64_native_run(&attempt, NULL, sites, 2, dispatch) == -1);
    assert(!close(pipefd[1]));
    char received;
    assert(read(pipefd[0], &received, 1) == 0 && !close(pipefd[0]));
    assert(!calls && attempt.pc == (uintptr_t)after_miss);
    rl_ctx unexpected = c;
    unexpected.pc = (uintptr_t)first;
    unexpected.r[4] = 1;
    assert(rl_x64_native_run(&unexpected, NULL, sites + 1, 1, dispatch) == -1);
    assert(!calls && !forwarded && unexpected.pc == (uintptr_t)first && unexpected.r[4] == 1);
    __asm__ volatile("stmxcsr %0; fnstcw %1" : "=m"(host_mxcsr), "=m"(host_fcw));
    assert(rl_x64_native_run(&c, NULL, sites, 2, dispatch) == 37);
    assert(calls == 2);
    uint32_t mxcsr;
    uint16_t fcw;
    __asm__ volatile("stmxcsr %0; fnstcw %1" : "=m"(mxcsr), "=m"(fcw));
    assert(mxcsr == host_mxcsr && fcw == host_fcw);
    assert(!sigaction(SIGILL, &saved, &restored) && restored.sa_handler == prior);
    assert(!sigaltstack(&old, &ss) && ss.ss_sp == host_stack);
    for (unsigned i = 0; i < 16; ++i)
        assert(stack[i] == 0xa5a5a5a5a5a5a5a5);
    puts("native x64: blocked SIGILL refused; import and syscall round trip passed");
}
#else
TEST(x64_native_transition)
{
    t_skip("Linux x86-64 host required");
}
#endif
