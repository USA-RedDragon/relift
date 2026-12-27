#ifndef ZEN2_SSE4A_H
#define ZEN2_SSE4A_H

#include <stdint.h>

#define SSE4A_IMM(name, prefix, modrm) \
    static __attribute__((noinline, noclone)) void \
    name(const uint64_t d[4], const uint64_t s[4], uint64_t r[4], unsigned raw) \
    { \
        __asm__ volatile( \
            "vmovdqu %[d], %%ymm0\n\t" \
            "vmovdqu %[s], %%ymm1\n\t" \
            "leaq .Lsse4a_resume%=(%%rip), %%rax\n\t" \
            "leaq .Lsse4a_table%=(%%rip), %%rdx\n\t" \
            "leaq (%%rdx,%[raw],8), %%rdx\n\t" \
            "jmp *%%rdx\n\t" \
            ".Lsse4a_table%=:\n\t" \
            ".set .Lsse4a_raw%=, 0\n\t" \
            ".rept 65536\n\t" \
            ".byte " prefix ", 0x0f, 0x78, " modrm ", .Lsse4a_raw%= & 255, .Lsse4a_raw%= >> 8\n\t" \
            ".byte 0xff, 0xe0\n\t" \
            ".set .Lsse4a_raw%=, .Lsse4a_raw%= + 1\n\t" \
            ".endr\n\t" \
            ".Lsse4a_resume%=:\n\t" \
            "vmovdqu %%ymm0, %[r]" \
            : [r] "=m" (*(uint64_t (*)[4])r) \
            : [d] "m" (*(const uint64_t (*)[4])d), [s] "m" (*(const uint64_t (*)[4])s), \
              [raw] "r" ((uint64_t)raw) \
            : "rax", "rdx", "xmm0", "xmm1"); \
    }

SSE4A_IMM(sse4a_extrqi, "0x66", "0xc0")
SSE4A_IMM(sse4a_insertqi, "0xf2", "0xc1")
#undef SSE4A_IMM

#define SSE4A_REG(name, instruction) \
    static void name(const uint64_t d[4], const uint64_t s[4], uint64_t r[4]) \
    { \
        __asm__ volatile( \
            "vmovdqu %[d], %%ymm0\n\t" \
            "vmovdqu %[s], %%ymm1\n\t" \
            instruction " %%xmm1, %%xmm0\n\t" \
            "vmovdqu %%ymm0, %[r]" \
            : [r] "=m" (*(uint64_t (*)[4])r) \
            : [d] "m" (*(const uint64_t (*)[4])d), [s] "m" (*(const uint64_t (*)[4])s) \
            : "xmm0", "xmm1"); \
    }

SSE4A_REG(sse4a_extrqr, "extrq")
SSE4A_REG(sse4a_insertqr, "insertq")
#undef SSE4A_REG

enum sse4a_form { SSE4A_EI, SSE4A_ER, SSE4A_II, SSE4A_IR };

static unsigned sse4a_probe(enum sse4a_form f, unsigned len, unsigned idx,
                            unsigned p, uint64_t d[4], uint64_t s[4])
{
    static const uint64_t initial_d[4] = {
        UINT64_C(0x96ab53c7ed204f81), UINT64_C(0x8267df49ac13e05b),
        UINT64_C(0x17de094ce28bf653), UINT64_C(0xbe5610d9f7843ca2),
    };
    static const uint64_t initial_s[4] = {
        UINT64_C(0x035ae961fc2748bd), UINT64_C(0xf4c135ab7209ed86),
        UINT64_C(0xca8427fb61d9e350), UINT64_C(0x2d1b87fe6305c94a),
    };
    for (unsigned w = 0; w < 4; ++w) {
        d[w] = initial_d[w];
        s[w] = initial_s[w];
        if (p == 22 || p == 23) {
            d[w] = s[w] = p == 22 ? 0 : UINT64_MAX;
        } else if (p == 24) {
            d[w] = initial_s[(w + 1) & 3] ^ (initial_d[w] >> 7);
            s[w] = initial_d[(w + 3) & 3] ^ (initial_s[w] << 9);
        }
    }
    if (p == 16) d[0] = ~d[0];
    if (p == 17) d[1] = ~d[1];
    if (p == 18) { d[2] = ~d[2]; d[3] = ~d[3]; }
    if (p == 19) s[0] = ~s[0];
    if (p == 20) s[1] = ~s[1];
    if (p == 21) { s[2] = ~s[2]; s[3] = ~s[3]; }

    unsigned hi = p < 16 ? p : 0;
    unsigned raw = len | (idx << 8) | ((hi & 3) << 6) | ((hi & 12) << 12);
    if (f == SSE4A_ER) s[0] = (s[0] & ~UINT64_C(0xffff)) | raw;
    if (f == SSE4A_IR) s[1] = (s[1] & ~UINT64_C(0xffff)) | raw;
    return raw;
}

static uint64_t sse4a_low_model(enum sse4a_form f, unsigned len, unsigned idx,
                               uint64_t d, uint64_t s)
{
    uint64_t mask = len ? (UINT64_C(1) << len) - 1 : UINT64_MAX;
    if (f == SSE4A_EI || f == SSE4A_ER) return (d >> idx) & mask;
    return (d & ~(mask << idx)) | ((s & mask) << idx);
}

struct sse4a_token { char tag; uint64_t literal; };

static struct sse4a_token sse4a_encode(uint64_t r, unsigned w, uint64_t d,
                                      uint64_t s, uint64_t model)
{
    char tag = r == model && w == 0 ? 'm' : r == d ? 'd' : r == s ? 's' :
               r == 0 ? 'z' : r == UINT64_MAX ? 'f' : 'x';
    return (struct sse4a_token){tag, r};
}

static uint64_t sse4a_decode(struct sse4a_token t, uint64_t d, uint64_t s, uint64_t model)
{
    switch (t.tag) {
    case 'm': return model;
    case 'd': return d;
    case 's': return s;
    case 'z': return 0;
    case 'f': return UINT64_MAX;
    default: return t.literal;
    }
}

static void sse4a_out_token(struct sse4a_token t)
{
    out_char(' ');
    out_char(t.tag);
    if (t.tag == 'x') out_hex(t.literal, 16);
}

static __attribute__((noinline, no_stack_protector)) int measure_sse4a(void)
{
    static const char *const names[] = {"ei", "er", "ii", "ir"};
    out_str("sse4a v1\n");
    for (enum sse4a_form f = SSE4A_EI; f <= SSE4A_IR; ++f) {
        for (unsigned len = 0; len < 64; ++len) {
            for (unsigned idx = 0; idx < 64; ++idx) {
                struct sse4a_token base[4];
                out_str("sse4a ");
                out_str(names[f]);
                out_char(' ');
                out_hex(len, 2);
                out_char(' ');
                out_hex(idx, 2);
                for (unsigned p = 0; p < 26; ++p) {
                    uint64_t d[4], s[4], r[4];
                    unsigned raw = sse4a_probe(f, len, idx, p, d, s);
                    switch (f) {
                    case SSE4A_EI: sse4a_extrqi(d, s, r, raw); break;
                    case SSE4A_ER: sse4a_extrqr(d, s, r); break;
                    case SSE4A_II: sse4a_insertqi(d, s, r, raw); break;
                    case SSE4A_IR: sse4a_insertqr(d, s, r); break;
                    }
                    uint64_t model = sse4a_low_model(f, len, idx, d[0], s[0]);
                    if (p != 0) {
                        unsigned differs = 0;
                        for (unsigned w = 0; w < 4; ++w)
                            differs |= r[w] != sse4a_decode(base[w], d[w], s[w], model);
                        if (!differs) continue;
                        out_char(' ');
                        out_hex(p, 2);
                    }
                    for (unsigned w = 0; w < 4; ++w) {
                        struct sse4a_token t = sse4a_encode(r[w], w, d[w], s[w], model);
                        if (p == 0) base[w] = t;
                        sse4a_out_token(t);
                    }
                }
                out_char('\n');
            }
        }
    }
    out_str("sse4a end\n");
    return 0;
}

#endif
