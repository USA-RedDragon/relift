#if defined(__linux__) && defined(__x86_64__)
#include <asm/prctl.h>
#include <sys/syscall.h>
#include <unistd.h>

#define XLAT(BYTES) __asm__ volatile (                                         \
    "leaq -128(%%rsp), %%rsp\n\tpushq $0xad7\n\tpopfq\n\t"                    \
    ".byte " BYTES "\n\tpushfq\n\tpopq %[flags]\n\tleaq 128(%%rsp), %%rsp"     \
    : "+a"(ax), [flags] "=r"(flags) : "b"(bx) : "cc", "memory")

#define SEG_XLAT(BYTES) __asm__ volatile (                                     \
    "mov %[set], %%edi\n\tmov %[base], %%rsi\n\tmov %[nr], %%eax\n\tsyscall\n\t" \
    "mov %%rax, %[status]\n\ttest %%rax, %%rax\n\tjne 1f\n\t"                 \
    "mov %[ax], %%rax\n\tleaq -128(%%rsp), %%rsp\n\tpushq $0xad7\n\tpopfq\n\t" \
    ".byte " BYTES "\n\tpushfq\n\tpopq %[flags]\n\tleaq 128(%%rsp), %%rsp\n\t"  \
    "mov %%rax, %[ax]\n\tmov %[set], %%edi\n\tmov %[saved], %%rsi\n\t"         \
    "mov %[nr], %%eax\n\tsyscall\n\tmov %%rax, %[status]\n\t1:"                \
    : [ax] "+&r"(ax), [flags] "=&r"(flags), [status] "=&r"(status)          \
    : "b"(bx), [base] "r"(base), [saved] "r"(saved), [set] "r"(set),          \
      [nr] "i"(SYS_arch_prctl)                                               \
    : "rax", "rdi", "rsi", "rcx", "r11", "cc", "memory")

static int native_check(unsigned k, const uint8_t *at, uint64_t expected)
{
    uint64_t ax = UINT64_C(0x123456789abcde81), flags = 0;
    uint64_t bx = (uintptr_t)at - 0x81;
    if (k < 2) {
        if (k == 0) { XLAT("0xd7"); }
        else { bx |= UINT64_C(0xaaaabbbb00000000); XLAT("0x67, 0xd7"); }
    } else {
        unsigned fs = !(k & 1);
        unsigned set = fs ? ARCH_SET_FS : ARCH_SET_GS;
        unsigned long saved;
        if (syscall(SYS_arch_prctl, fs ? ARCH_GET_FS : ARCH_GET_GS, &saved)) return 0;
        uintptr_t base = (uintptr_t)at - 0x71;
        long status;
        bx = k < 4 ? UINT64_C(0xfffffffffffffff0) : UINT64_C(0xaaaabbbbfffffff0);
        switch (k) {
            case 2: SEG_XLAT("0x64, 0xd7"); break;
            case 3: SEG_XLAT("0x65, 0xd7"); break;
            case 4: SEG_XLAT("0x64, 0x67, 0xd7"); break;
            default: SEG_XLAT("0x65, 0x67, 0xd7"); break;
        }
        if (status) return 0;
    }
    return ax == expected && (flags & 0x8d5) == 0x8d5;
}
#endif

#include <setjmp.h>
#include <signal.h>

static sigjmp_buf resume;
#if defined(__linux__) && defined(__x86_64__)
#include <ucontext.h>
static volatile uint64_t fault_ax, fault_flags;
#endif

static void fault(int sig, siginfo_t *info, void *ctx)
{
    (void)sig;
    (void)info;
    (void)ctx;
#if defined(__linux__) && defined(__x86_64__)
    const ucontext_t *u = ctx;
    fault_ax = (uint64_t)u->uc_mcontext.gregs[REG_RAX];
    fault_flags = (uint64_t)u->uc_mcontext.gregs[REG_EFL];
#endif
    siglongjmp(resume, 1);
}

static void init(rl_ctx *c)
{
    memset(c, 0, sizeof *c);
    c->time.budget = INT64_MAX;
    c->r[0] = UINT64_C(0x123456789abcde81);
    c->cf = c->pf = c->af = c->zf = c->sf = c->of = c->df = 1;
    c->fs_base = 0x2000;
    c->gs_base = 0x4000;
}

int main(void)
{
    uint8_t *mem = mmap(NULL, 0x8000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (mem == MAP_FAILED || case_count != 6) return 2;
    static rl_ctx c;
    unsigned native = 0;
#if defined(__linux__) && defined(__x86_64__)
    uint8_t *native_mem = mmap(NULL, 0x1000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_32BIT, -1, 0);
    if (native_mem == MAP_FAILED) return 3;
    native_mem[0x191] = 0x2a;
    native = 1;
#endif
    printf("native-xlat=%u\n", native);
    const unsigned offsets[] = {0x191, 0x71, 0x2191, 0x4191, 0x2071, 0x4071};
    for (unsigned k = 0; k < case_count; k++) {
        init(&c);
        c.r[3] = (k == 1 || k >= 4) ? UINT64_C(0xaaaabbbbfffffff0) : 0x110;
        memset(mem, 0xa5, 0x8000);
        mem[offsets[k]] = 0x2a;
        next_pc = 0;
        uint64_t ret = cases[k](&c, mem);
        uint64_t flags = rl_x64_rflags(&c) & 0xcd5;
        if (c.pend.kind != RL_PEND_NONE || flags != 0xcd5 || c.r[0] != UINT64_C(0x123456789abcde2a) || mem[offsets[k]] != 0x2a) return 4;
#if defined(__linux__) && defined(__x86_64__)
        if (!native_check(k, native_mem + 0x191, c.r[0])) return 5;
#endif
        printf("%llx %llx %llx\n", (unsigned long long)c.r[0], (unsigned long long)flags, (unsigned long long)(next_pc ? next_pc : ret));
    }
    struct sigaction sa = {0};
    sa.sa_sigaction = fault;
    sa.sa_flags = SA_SIGINFO;
    if (sigaction(SIGSEGV, &sa, NULL) || sigaction(SIGBUS, &sa, NULL) || mprotect(mem, 0x8000, PROT_NONE)) return 6;
    init(&c);
    c.r[3] = 0x110;
    if (sigsetjmp(resume, 1) == 0) {
        cases[0](&c, mem);
        return 7;
    }
    if (c.r[0] != UINT64_C(0x123456789abcde81) || (rl_x64_rflags(&c) & 0xcd5) != 0xcd5) return 8;
#if defined(__linux__) && defined(__x86_64__)
    if (mprotect(native_mem, 0x1000, PROT_NONE)) return 9;
    if (sigsetjmp(resume, 1) == 0) {
        uint64_t ax = UINT64_C(0x123456789abcde81), flags;
        uint64_t bx = (uintptr_t)native_mem;
        XLAT("0xd7");
        return 10;
    }
    if (fault_ax != UINT64_C(0x123456789abcde81) || (fault_flags & 0x8d5) != 0x8d5) return 11;
#endif
    return 0;
}
