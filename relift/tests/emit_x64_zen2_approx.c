#if defined(__x86_64__) && (defined(__GNUC__) || defined(__clang__))
#include <cpuid.h>

static int native_ok(void)
{
    unsigned a, b, c, d, sig;
    if (!__get_cpuid(0, &a, &b, &c, &d) || b != 0x68747541u || d != 0x69746e65u || c != 0x444d4163u) return 0;
    return __get_cpuid(1, &sig, &b, &c, &d) &&
        (sig == 0x00870f10u || sig == 0x00a60f12u) && __builtin_cpu_supports("avx");
}

#define NATIVE(BYTES) __asm__ volatile (                                      \
    "vmovdqu %[old], %%ymm0\n\tvmovdqu %[merge], %%ymm1\n\t"                 \
    "vmovdqu %[src], %%ymm2\n\t.byte " BYTES "\n\tvmovdqu %%ymm0, %[out]"   \
    : [out] "=m" (*out)                                                       \
    : [old] "m" (*old), [merge] "m" (*merge), [src] "m" (*src), "d"(src)       \
    : "xmm0", "xmm1", "xmm2", "memory")

#define SIX(BASE,OP,RM) \
    case BASE: NATIVE("0x0f," OP "," RM); break; \
    case BASE+1: NATIVE("0xf3,0x0f," OP "," RM); break; \
    case BASE+2: NATIVE("0xc5,0xf8," OP "," RM); break; \
    case BASE+3: NATIVE("0xc5,0xfc," OP "," RM); break; \
    case BASE+4: NATIVE("0xc5,0xf2," OP "," RM); break; \
    case BASE+5: NATIVE("0xc5,0xf6," OP "," RM); break

typedef uint32_t word8[8];

static int native_check(unsigned k, const word8 *old, const word8 *merge,
                        const word8 *src, const word8 *want, uint32_t mxcsr)
{
    word8 out;
    uint32_t saved, after;
    __asm__ volatile ("stmxcsr %0\n\tldmxcsr %1" : "=m" (saved) : "m" (mxcsr));
    switch (k) {
        SIX(0,"0x52","0xc2");
        SIX(6,"0x52","0x02");
        SIX(12,"0x53","0xc2");
        SIX(18,"0x53","0x02");
        default: abort();
    }
    __asm__ volatile ("stmxcsr %0\n\tldmxcsr %1\n\tvzeroupper" : "=m" (after) : "m" (saved) : "xmm0", "xmm1", "xmm2");
    return after == mxcsr && memcmp(out, *want, sizeof out) == 0;
}
#else
static int native_ok(void) { return 0; }
#endif

#include <unistd.h>

int main(void)
{
    long page = sysconf(_SC_PAGESIZE);
    if (page <= 0 || case_count != 24) return 2;
    uint8_t *map = mmap(NULL, (size_t)page * 2, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (map == MAP_FAILED || mprotect(map + page, (size_t)page, PROT_NONE)) return 2;
    unsigned count = sizeof vectors / sizeof vectors[0];
    int native = native_ok();
    printf("native-zen2-approx=%d\n", native);
    for (unsigned k = 0; k < case_count; ++k) {
        unsigned form = k % 6;
        unsigned n = form == 1 || form >= 4 ? 1 : form == 3 ? 8 : 4;
        for (unsigned mode = 0; mode < 4; ++mode) {
            for (unsigned i = 0; i < count; ++i) {
                static rl_ctx c;
                memset(&c, 0, sizeof c);
                c.time.budget = INT64_MAX;
                c.mxcsr = ((i & 1u) ? 0x3fu : 0u) | (mode * 0x2000u) | ((mode & 1u) << 6) | ((mode & 2u) << 14);
                uint32_t mxcsr = c.mxcsr;
                c.cf = c.df = c.of = 1;
                c.r[2] = (uint64_t)page - n * 4u;
                _Alignas(32) uint32_t data[8];
                uint32_t old[8], merge[8], other[8], actual[8];
                unsigned col = k < 12 ? 2 : 1;
                for (unsigned j = 0; j < 8; ++j) {
                    data[j] = vectors[(i + j) % count][0];
                    other[j] = vectors[(i + j) % count][col] == 0xff800000u ? 0u : 0x80000000u;
                    old[j] = 0x11223300u + j;
                    merge[j] = 0x55667700u + j;
                }
                memcpy(&c.xmm[0], old, 16);
                memcpy(&c.ymmh[0], old + 4, 16);
                memcpy(&c.xmm[1], merge, 16);
                memcpy(&c.ymmh[1], merge + 4, 16);
                unsigned reg = (k / 6) % 2 == 0;
                const uint32_t *source = reg ? data : other;
                memcpy(&c.xmm[2], source, 16);
                memcpy(&c.ymmh[2], source + 4, 16);
                memcpy(map + c.r[2], reg ? other : data, n * 4u);
                next_pc = 0;
                uint64_t next = cases[k](&c, map);
                if (c.pend.kind != RL_PEND_NONE || c.mxcsr != mxcsr || (rl_x64_rflags(&c) & 0xcd5u) != 0xc01u) return 3;
                memcpy(actual, &c.xmm[0], 16);
                memcpy(actual + 4, &c.ymmh[0], 16);
#if defined(__x86_64__) && (defined(__GNUC__) || defined(__clang__))
                if (native && !native_check(k, &old, &merge, &data, &actual, mxcsr)) {
                    fprintf(stderr, "native mismatch: form %u mode %u input %u\n", k, mode, i);
                    return 4;
                }
#endif
                printf("%llx", (unsigned long long)(next_pc ? next_pc : next));
                for (unsigned j = 0; j < 8; ++j) printf(" %08x", actual[j]);
                putchar('\n');
            }
        }
    }
    return 0;
}
