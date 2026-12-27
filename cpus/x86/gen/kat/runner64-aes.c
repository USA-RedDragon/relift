#include <cpuid.h>
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#define CASE(name, insn, ops)                                               \
    case name:                                                              \
        __asm__ volatile ("vmovdqu %[a], %%ymm0\n\t"                         \
                          "vmovdqu %[a], %%ymm1\n\t"                         \
                          "vmovdqu %[b], %%ymm2\n\t"                         \
                          insn " " ops "\n\tvmovdqu %%ymm0, %[out]"         \
                          : [out] "=m" (*r) : [a] "m" (*a), [b] "m" (*b)   \
                          : "xmm0", "xmm1", "xmm2");                       \
        break

#define TWO(name, op) \
    CASE(name, op, "%%xmm2, %%xmm0"); \
    CASE((name) + 6, "v" op, "%%xmm2, %%xmm0")
#define THREE(name, op) \
    CASE(name, op, "%%xmm2, %%xmm0"); \
    CASE((name) + 6, "v" op, "%%xmm2, %%xmm1, %%xmm0")

static uint64_t sample(uint64_t *s)
{
    *s ^= *s << 13;
    *s ^= *s >> 7;
    *s ^= *s << 17;
    return *s;
}

typedef uint64_t vec[4];

static void run(unsigned k, const vec *a, const vec *b, vec *r)
{
    switch (k) {
        TWO(0, "aesimc");
        THREE(1, "aesenc");
        THREE(2, "aesenclast");
        THREE(3, "aesdec");
        THREE(4, "aesdeclast");
        CASE(5, "aeskeygenassist", "$0x1b, %%xmm2, %%xmm0");
        CASE(11, "vaeskeygenassist", "$0x1b, %%xmm2, %%xmm0");
        default: abort();
    }
}

int main(void)
{
    unsigned a, b, c, d;
    if (!__get_cpuid(1, &a, &b, &c, &d) || !(c & bit_AES) || !__builtin_cpu_supports("avx")) return 2;
    fprintf(stderr, "synthetic AES/AVX samples: CPUID.1:EAX=%08x\n", a);
    uint64_t seed = UINT64_C(0x6f4ad3b51aef2399);
    for (unsigned i = 0; i < 24; ++i) {
        vec x, y, r, ref;
        for (unsigned q = 0; q < 4; ++q) { x[q] = sample(&seed); y[q] = sample(&seed); }
        for (unsigned op = 0; op < 6; ++op) {
            run(op, &x, &y, &ref);
            run(op + 6, &x, &y, &r);
            if (ref[0] != r[0] || ref[1] != r[1] || ref[2] != x[2] || ref[3] != x[3] || r[2] || r[3]) return 3;
            printf("%u %016" PRIx64 "%016" PRIx64 " %016" PRIx64 "%016" PRIx64 " %016" PRIx64 "%016" PRIx64 "\n",
                   op, x[1], x[0], y[1], y[0], ref[1], ref[0]);
        }
    }
    return 0;
}
