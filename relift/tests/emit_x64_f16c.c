#if defined(__x86_64__)
#include <cpuid.h>

#define CONVERT(V, D, I) "vcvtps2ph $" #I ", %%" #V "0, " D "\n\t"
#define EXEC_V(V, I) do {                                                            \
    if (memory)                                                                      \
        __asm__ volatile ("vmovdqu %1, %%ymm0\n\t" CONVERT(V, "(%0)", I)              \
                          :: "r"(dst_mem), "m"(*src) : "ymm0", "memory");              \
    else                                                                             \
        __asm__ volatile ("vmovdqu %1, %%ymm0\n\tvmovdqu %0, %%ymm1\n\t"               \
                          CONVERT(V, "%%xmm1", I) "vmovdqu %%ymm1, %0"                \
                          : "+m"(*dst_reg) : "m"(*src) : "ymm0", "ymm1");            \
} while (0)
#define EXEC(I) do { if (wide) EXEC_V(ymm, I); else EXEC_V(xmm, I); } while (0)

static unsigned native_half(unsigned wide, unsigned memory, unsigned immediate, unsigned mx,
                            const uint32_t (*src)[8], uint8_t *dst_mem, uint8_t (*dst_reg)[32])
{
    unsigned save, result;
    __asm__ volatile ("stmxcsr %0\n\tldmxcsr %1" : "=m"(save) : "m"(mx) : "memory");
    switch (immediate) {
        case 0: EXEC(0); break;
        case 1: EXEC(1); break;
        case 2: EXEC(2); break;
        case 3: EXEC(3); break;
        case 4: EXEC(4); break;
        case 0xfd: EXEC(0xfd); break;
        default: abort();
    }
    __asm__ volatile ("stmxcsr %0\n\tldmxcsr %1\n\tvzeroupper" : "=m"(result) : "m"(save) : "memory");
    return result;
}

static unsigned f16c_available(void)
{
    unsigned a, b, c, d;
    if (!__get_cpuid(1, &a, &b, &c, &d) || (c & (7u << 27)) != (7u << 27))
        return 0;
    __asm__ volatile ("xgetbv" : "=a"(a), "=d"(d) : "c"(0));
    return (a & 6) == 6;
}
#endif

static void put_hex(const uint8_t *bytes, unsigned n)
{
    for (unsigned i = 0; i < n; ++i)
        printf("%02x", bytes[i]);
}

int main(void)
{
    unsigned k, mod, imm, ctl, hardware = 0;
#if defined(__x86_64__)
    hardware = f16c_available();
#endif
    printf("native-f16c=%u\n", hardware);
    while (scanf("%u %u %x %x", &k, &mod, &imm, &ctl) == 4) {
        uint32_t src[8];
        for (unsigned i = 0; i < 8; ++i)
            if (scanf("%x", &src[i]) != 1) return 2;
        if (k >= case_count) return 2;
        rl_ctx c = {0};
        c.time.budget = INT64_MAX;
        c.mxcsr = ctl;
        c.r[0] = 3;
        memcpy(&c.xmm[0], src, 16);
        memcpy(&c.ymmh[0], src + 4, 16);
        c.xmm[1] = ~(rl_u128)0;
        c.ymmh[1] = ~(rl_u128)0;
        uint8_t mem[32];
        memset(mem, 0xa5, sizeof mem);
        cases[k](&c, mem);
        if (c.pend.kind != RL_PEND_NONE) return 3;
        uint8_t reg[32];
        memcpy(reg, &c.xmm[1], 16);
        memcpy(reg + 16, &c.ymmh[1], 16);
#if defined(__x86_64__)
        if (hardware) {
            uint8_t native_reg[32], native_mem[32];
            memset(native_reg, 0xff, sizeof native_reg);
            memset(native_mem, 0xa5, sizeof native_mem);
            unsigned mx = native_half(mod & 1, mod >> 1, imm, ctl, &src, native_mem + 3, &native_reg);
            if (c.mxcsr != mx || memcmp(reg, native_reg, sizeof reg) || memcmp(mem, native_mem, sizeof mem)) {
                fprintf(stderr, "case %u ctl %x: lifted MXCSR %x, native %x\n", k, ctl, c.mxcsr, mx);
                return 4;
            }
        }
#endif
        printf("%x ", c.mxcsr);
        put_hex(reg, sizeof reg);
        putchar(' ');
        put_hex(mem, sizeof mem);
        putchar('\n');
    }
    return feof(stdin) ? 0 : 2;
}
