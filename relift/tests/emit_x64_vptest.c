#if defined(__x86_64__)
#include <cpuid.h>

static unsigned avx_available(void)
{
    unsigned a, b, c, d;
    if (!__get_cpuid(1, &a, &b, &c, &d) || (c & (3u << 27)) != (3u << 27))
        return 0;
    __asm__ volatile ("xgetbv" : "=a"(a), "=d"(d) : "c"(0));
    return (a & 6) == 6;
}

#define TEST(P, M) __asm__ volatile (                                         \
    "vmovdqu (%[a]), %%ymm0\n\tvmovdqu (%%rax), %%ymm1\n\t"                 \
    "leaq -128(%%rsp), %%rsp\n\tpushq $0xad7\n\tpopfq\n\t"                    \
    ".byte 0xc4, 0xe2, " #P ", 0x17, " #M "\n\tpushfq\n\tpopq %[flags]\n\t" \
    "leaq 128(%%rsp), %%rsp\n\tvzeroupper"                                    \
    : [flags] "=r"(flags) : [a] "r"(a), "a"(b) : "ymm0", "ymm1", "cc", "memory")

static unsigned native_flags(unsigned k, const void *a, const void *b)
{
    uint64_t flags;
    switch (k) {
        case 0: TEST(0x79, 0xc1); break;
        case 1: TEST(0x79, 0x00); break;
        case 2: TEST(0x7d, 0xc1); break;
        case 3: TEST(0x7d, 0x00); break;
        default: abort();
    }
    return flags & 0x8d5;
}
#endif

int main(void)
{
    unsigned k, hardware = 0;
#if defined(__x86_64__)
    hardware = avx_available();
#endif
    printf("native-avx=%u\n", hardware);
    while (scanf("%u", &k) == 1) {
        uint8_t a[32] = {0}, b[32] = {0}, mem[48] = {0}, initial[48];
        for (unsigned i = 0; i < 4; i++) {
            unsigned byte;
            if (scanf("%x", &byte) != 1 || byte > 255) return 2;
            (i < 2 ? a : b)[(i % 2) * 16] = (uint8_t)byte;
        }
        if (k >= case_count) return 2;
        memcpy(mem + 16, b, sizeof b);
        mem[0] = b[0] ^ 1;
        memcpy(initial, mem, sizeof initial);
        if (k & 1) { b[0] ^= 1; b[16] ^= 1; }
        rl_ctx c = {0};
        c.time.budget = INT64_MAX;
        c.mxcsr = 0x1fa5;
        c.r[0] = 16;
        c.cf = c.pf = c.af = c.zf = c.sf = c.of = 1;
        memcpy(&c.xmm[0], a, 16);
        memcpy(&c.ymmh[0], a + 16, 16);
        memcpy(&c.xmm[1], b, 16);
        memcpy(&c.ymmh[1], b + 16, 16);
        next_pc = 0;
        uint64_t r = cases[k](&c, mem);
        if (c.pend.kind != RL_PEND_NONE || c.mxcsr != 0x1fa5 || c.r[0] != 16 ||
            memcmp(a, &c.xmm[0], 16) || memcmp(a + 16, &c.ymmh[0], 16) ||
            memcmp(b, &c.xmm[1], 16) || memcmp(b + 16, &c.ymmh[1], 16) ||
            memcmp(initial, mem, sizeof mem)) return 3;
        unsigned flags = rl_x64_rflags(&c) & 0x8d5;
#if defined(__x86_64__)
        if (hardware) {
            unsigned native = native_flags(k, a, (k & 1) ? initial + 16 : b);
            if (flags != native) {
                fprintf(stderr, "VPTEST case %u: emitted flags %x, native %x\n", k, flags, native);
                return 4;
            }
        }
#endif
        printf("%x %llx\n", flags, (unsigned long long)(next_pc ? next_pc : r));
    }
    return feof(stdin) ? 0 : 2;
}