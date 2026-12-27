#include <stddef.h>
#include <stdint.h>

#define DOMAIN (UINT64_C(1) << 32)
#define BLOCK 32768u
#define MXCSR UINT32_C(0x1f80)

typedef uint32_t words4[4];
typedef uint32_t words8[8];

static char output[65536];
static size_t buffered;
static int io_error;

static void flush(void)
{
    size_t done = 0;
    while (done < buffered && !io_error) {
        register long ret __asm__("rax") = 1;
        __asm__ volatile ("syscall" : "+a"(ret) : "D"(1L), "S"(output + done), "d"(buffered - done) : "rcx", "r11", "memory");
        if (ret == -4) continue;
        if (ret <= 0) { io_error = 1; break; }
        done += (size_t)ret;
    }
    buffered = 0;
}

static void out_char(char c)
{
    if (buffered == sizeof output) flush();
    if (!io_error) output[buffered++] = c;
}

static void out_str(const char *s)
{
    for (; *s; ++s) out_char(*s);
}

static void out_hex(uint64_t n, unsigned digits)
{
    static const char hex[] = "0123456789abcdef";
    for (; digits; --digits) out_char(hex[(n >> (4 * (digits - 1))) & 15]);
}

static void field(uint64_t n, unsigned digits)
{
    out_char(' ');
    out_hex(n, digits);
}

struct cpuid { uint32_t a, b, c, d; };

static struct cpuid cpuid(uint32_t leaf)
{
    struct cpuid x;
    __asm__ volatile ("cpuid" : "=a"(x.a), "=b"(x.b), "=c"(x.c), "=d"(x.d) : "a"(leaf), "c"(0));
    return x;
}

static uint32_t mx_read(void)
{
    uint32_t v;
    __asm__ volatile ("stmxcsr %0" : "=m"(v));
    return v;
}

static void mx_set(uint32_t v)
{
    __asm__ volatile ("ldmxcsr %0" :: "m"(v));
}

#define SCALAR(NAME, INSN)                                                       \
static void NAME(const uint32_t *in, uint32_t *out, size_t n)                      \
{                                                                                \
    for (size_t i = 0; i < n; ++i)                                                \
        __asm__ volatile ("movd %1, %%xmm0\n\t" INSN "\n\tmovd %%xmm0, %0"      \
                          : "=m"(out[i]) : "m"(in[i]) : "xmm0");                 \
}

#define PACKED(NAME, INSN, TYPE, WIDTH, REG, MOVE)                                 \
static void NAME(const uint32_t *in, uint32_t *out, size_t n)                      \
{                                                                                \
    for (size_t i = 0; i < n; i += WIDTH)                                          \
        __asm__ volatile (MOVE " %1, %%" REG "0\n\t" INSN " %%" REG "0, %%" REG "0\n\t" \
                          MOVE " %%" REG "0, %0"                                 \
                          : "=m"(*(TYPE *)(out + i))                              \
                          : "m"(*(const TYPE *)(in + i)) : "xmm0");                \
}

SCALAR(rcpss, "rcpss %%xmm0, %%xmm0")
SCALAR(rsqrtss, "rsqrtss %%xmm0, %%xmm0")
SCALAR(vrcpss, "vrcpss %%xmm0, %%xmm0, %%xmm0")
SCALAR(vrsqrtss, "vrsqrtss %%xmm0, %%xmm0, %%xmm0")
PACKED(rcpps, "rcpps", words4, 4, "xmm", "movups")
PACKED(rsqrtps, "rsqrtps", words4, 4, "xmm", "movups")
PACKED(vrcpps128, "vrcpps", words4, 4, "xmm", "vmovups")
PACKED(vrsqrtps128, "vrsqrtps", words4, 4, "xmm", "vmovups")
PACKED(vrcpps256, "vrcpps", words8, 8, "ymm", "vmovups")
PACKED(vrsqrtps256, "vrsqrtps", words8, 8, "ymm", "vmovups")

static const struct form {
    const char *name;
    void (*run)(const uint32_t *, uint32_t *, size_t);
} forms[] = {
    {"rcpps", rcpps}, {"rsqrtps", rsqrtps}, {"rcpss", rcpss}, {"rsqrtss", rsqrtss},
    {"vrcpps128", vrcpps128}, {"vrsqrtps128", vrsqrtps128}, {"vrcpss", vrcpss}, {"vrsqrtss", vrsqrtss},
    {"vrcpps256", vrcpps256}, {"vrsqrtps256", vrsqrtps256},
};

#define UPPER(NAME, INSN)                                                         \
static void NAME(const words8 *a, const words8 *b, const words8 *c, words8 *out)   \
{                                                                                \
    __asm__ volatile ("vmovups %1, %%ymm0\n\tvmovups %2, %%ymm1\n\tvmovups %3, %%ymm2\n\t" \
                      INSN "\n\tvmovups %%ymm0, %0\n\tvzeroupper"                 \
                      : "=m"(*out) : "m"(*a), "m"(*b), "m"(*c)                   \
                      : "xmm0", "xmm1", "xmm2");                                \
}
UPPER(urcpps, "rcpps %%xmm2, %%xmm0")
UPPER(ursqrtps, "rsqrtps %%xmm2, %%xmm0")
UPPER(urcpss, "rcpss %%xmm2, %%xmm0")
UPPER(ursqrtss, "rsqrtss %%xmm2, %%xmm0")
UPPER(uvrcpps128, "vrcpps %%xmm2, %%xmm0")
UPPER(uvrsqrtps128, "vrsqrtps %%xmm2, %%xmm0")
UPPER(uvrcpss, "vrcpss %%xmm2, %%xmm1, %%xmm0")
UPPER(uvrsqrtss, "vrsqrtss %%xmm2, %%xmm1, %%xmm0")
UPPER(uvrcpps256, "vrcpps %%ymm2, %%ymm0")
UPPER(uvrsqrtps256, "vrsqrtps %%ymm2, %%ymm0")

static void (*const uppers[])(const words8 *, const words8 *, const words8 *, words8 *) = {
    urcpps, ursqrtps, urcpss, ursqrtss, uvrcpps128, uvrsqrtps128, uvrcpss, uvrsqrtss, uvrcpps256, uvrsqrtps256,
};

static uint32_t mx_mode(unsigned m)
{
    return MXCSR | ((m & 1) << 6) | ((m & 2) << 14);
}

static int upper_rows(void)
{
    const words8 seed = {0x00000000, 0x80000000, 0x00000001, 0x807fffff, 0x7f800000, 0xff800000, 0x7f812345, 0xffc12345};
    for (unsigned f = 0; f < sizeof(forms) / sizeof(*forms); ++f) {
        for (unsigned m = 0; m < 4; ++m) {
            for (unsigned i = 0; i < 8; ++i) {
                words8 dst, merge, src, got;
                for (unsigned j = 0; j < 8; ++j) {
                    dst[j] = 0x31415926u + i * 0x13579bdu + j * 0x9e3779b9u;
                    merge[j] = ~dst[j] ^ 0x5a5a5a5au;
                    src[j] = seed[(i + j) & 7];
                }
                uint32_t mx = mx_mode(m);
                mx_set(mx);
                uppers[f](&dst, &merge, &src, &got);
                if (mx_read() != mx) return 1;
                out_str("U"); field(f, 2); field(m, 1); field(i, 1);
                for (unsigned j = 0; j < 8; ++j) field(got[j], 8);
                out_char('\n');
            }
        }
    }
    return io_error;
}

static void record(char kind, unsigned tag, unsigned mode, uint64_t start, size_t n, uint32_t result, uint32_t step)
{
    out_char(kind); field(tag, 2); field(mode, 1); field(start, 8); field(n, 4);
    field(result, 8); field(step, 8); out_char('\n');
}

static void runs(char kind, unsigned tag, unsigned mode, uint64_t start, const uint32_t *v, const uint32_t *base, size_t n)
{
    size_t i = 0;
    while (i < n) {
        if (base && base[i] == v[i]) { ++i; continue; }
        size_t j = i + 1;
        uint32_t step = j < n && (!base || base[j] != v[j]) ? v[j] - v[i] : 0;
        while (j < n && v[j] - v[j-1] == step && (!base || base[j] != v[j])) ++j;
        record(kind, tag, mode, start + i, j - i, v[i], step);
        i = j;
    }
}

static int capture(uint64_t first, uint64_t count)
{
    _Alignas(32) static uint32_t input[BLOCK], canonical[2][BLOCK], observed[BLOCK];
    const unsigned length = sizeof(forms) / sizeof(*forms);
    uint64_t end = first + count;
    for (uint64_t at = first; at < end && !io_error; ) {
        size_t n = end - at < BLOCK ? (size_t)(end - at) : BLOCK;
        size_t np = (n + 7) & ~(size_t)7;
        for (size_t i = 0; i < np; ++i) input[i] = (uint32_t)(at + i);
        mx_set(MXCSR);
        vrcpps256(input, canonical[0], np);
        vrsqrtps256(input, canonical[1], np);
        __asm__ volatile ("vzeroupper" ::: "xmm0");
        if (mx_read() != MXCSR) return 1;
        for (unsigned op = 0; op < 2; ++op) runs('R', op, 0, at, canonical[op], NULL, n);
        for (unsigned m = 0; m < 4; ++m) {
            uint32_t mx = mx_mode(m);
            mx_set(mx);
            for (unsigned f = 0; f < length; ++f) {
                if (m == 0 && f >= 8) continue;
                forms[f].run(input, observed, np);
                if (f >= 8) __asm__ volatile ("vzeroupper" ::: "xmm0");
                if (mx_read() != mx) return 1;
                uint32_t *base = canonical[f & 1];
                size_t i = 0;
                while (i < n && base[i] == observed[i]) ++i;
                if (i != n) runs('D', f, m, at + i, observed + i, base + i, n - i);
            }
        }
        at += n;
    }
    return io_error;
}

#include "zen2_sse4a.h"

#ifdef CAPTURE_TEST
static int parse_hex(const char *p, uint64_t *out)
{
    if (!*p) return 0;
    uint64_t n = 0;
    for (; *p; ++p) {
        unsigned d;
        if (*p >= '0' && *p <= '9') d = (unsigned)(*p - '0');
        else if (*p >= 'a' && *p <= 'f') d = (unsigned)(*p - 'a' + 10);
        else return 0;
        if (n > (DOMAIN - d) / 16) return 0;
        n = n * 16 + d;
    }
    *out = n;
    return 1;
}
#endif

__attribute__((used)) static int run_main(const uintptr_t *stack)
{
    struct cpuid vendor = cpuid(0), sig = cpuid(1), ext = cpuid(0x80000000);
    unsigned family = (sig.a >> 8) & 15u, model = (sig.a >> 4) & 15u;
    if (family == 15 || family == 6) model |= (sig.a >> 12) & 240u;
    if (family == 15) family += (sig.a >> 20) & 255u;
    const int amd = vendor.b == 0x68747541u && vendor.d == 0x69746e65u && vendor.c == 0x444d4163u;
    uint64_t start = 0, count = DOMAIN;
    int sse = 1;
#ifndef CAPTURE_TEST
    out_str("CAPTURE-ZEN2-1");
    if (!amd || family != 0x17 || model != 0x71 || stack[0] != 1) {
        out_str(" refused: requires AuthenticAMD family 17h model 71h with no arguments\n");
        flush();
        return 2;
    }
#else
    out_str("CAPTURE-TEST-NOT-ZEN2-1");
    if (stack[0] == 3) {
        if (!parse_hex((const char *)stack[2], &start) || !parse_hex((const char *)stack[3], &count) || count > DOMAIN - start) {
            out_str(" invalid hex start/count\n"); flush(); return 2;
        }
        sse = count == 0;
    } else if (stack[0] != 1) {
        out_str(" invalid arguments\n"); flush(); return 2;
    }
    (void)amd;
#endif
    field(sig.a, 8); field(family, 2); field(model, 2); field(sig.a & 15, 1);
    if (vendor.a < 1 || (sig.c & (3u << 27)) != (3u << 27) || ext.a < 0x80000001u || !(cpuid(0x80000001).c & (1u << 6))) {
        out_str(" refused: AVX or SSE4A unavailable\n"); flush(); return 2;
    }
    uint32_t xlo, xhi;
    __asm__ volatile ("xgetbv" : "=a"(xlo), "=d"(xhi) : "c"(0));
    if ((xlo & 6) != 6) { out_str(" refused: OS AVX state unavailable\n"); flush(); return 2; }
    field(((uint64_t)xhi << 32) | xlo, 16);
    field(start, 9); field(count, 9); out_char('\n');
    for (unsigned f = 0; f < sizeof(forms) / sizeof(*forms); ++f) {
        out_str("FORM"); field(f, 2); out_char(' '); out_str(forms[f].name); out_char('\n');
    }
    uint32_t old = mx_read();
    int upper_failed = upper_rows();
    mx_set(MXCSR);
    if (upper_failed || (sse && (measure_sse4a() || mx_read() != MXCSR)) || capture(start, count)) {
        out_str("ERROR capture failed\n"); flush(); mx_set(old); return 1;
    }
    out_str("END\n");
    flush();
    mx_set(old);
    return io_error;
}

__asm__(".text\n.globl _start\n.type _start,@function\n_start:\n"
        "mov %rsp,%rdi\nand $-16,%rsp\ncall run_main\nmov %eax,%edi\nmov $60,%eax\nsyscall\nud2\n"
        ".size _start,.-_start\n");
