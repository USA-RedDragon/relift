/**
 * @file datacheck.c
 * @brief The game data check of mobile apps (relift/datacheck.h) and the SHA-256 it hashes with (FIPS 180-4).
 */
#include <relift/datacheck.h>

#include "core.h"
#include "data_sha256.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static const uint32_t K[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
};

static uint32_t ror(uint32_t x, unsigned n) { return (x >> n) | (x << (32 - n)); }

static void block(rl_data_sha256_state *s, const uint8_t *p)
{
    uint32_t w[64];
    for (int i = 0; i < 16; i++)
        w[i] = (uint32_t)p[4 * i] << 24 | (uint32_t)p[4 * i + 1] << 16 | (uint32_t)p[4 * i + 2] << 8 | p[4 * i + 3];
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = ror(w[i - 15], 7) ^ ror(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = ror(w[i - 2], 17) ^ ror(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = s->h[0], b = s->h[1], c = s->h[2], d = s->h[3], e = s->h[4], f = s->h[5], g = s->h[6], h = s->h[7];
    for (int i = 0; i < 64; i++) {
        uint32_t t1 = h + (ror(e, 6) ^ ror(e, 11) ^ ror(e, 25)) + ((e & f) ^ (~e & g)) + K[i] + w[i];
        uint32_t t2 = (ror(a, 2) ^ ror(a, 13) ^ ror(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
        h = g;
        g = f;
        f = e;
        e = d + t1;
        d = c;
        c = b;
        b = a;
        a = t1 + t2;
    }
    s->h[0] += a;
    s->h[1] += b;
    s->h[2] += c;
    s->h[3] += d;
    s->h[4] += e;
    s->h[5] += f;
    s->h[6] += g;
    s->h[7] += h;
}

static void blocks_portable(uint32_t h[8], const uint8_t *p, size_t n)
{
    rl_data_sha256_state s;
    memcpy(s.h, h, sizeof s.h);
    for (; n; n--, p += 64)
        block(&s, p);
    memcpy(h, s.h, sizeof s.h);
}

#if defined(__x86_64__)
#include <cpuid.h>
#include <immintrin.h>

/*
 * SHA-NI keeps the state as ABEF and CDGH (words 3 to 0); SHA256RNDS2 does two rounds and returns the new ABEF, the old
 * ABEF being the new CDGH. W(t) = MSG2(MSG1(W(t-4), W(t-3)) + W(t-1..t-2 aligned), W(t-1)), four words at a time.
 */
__attribute__((target("sha,ssse3,sse4.1"))) static void blocks_x86(uint32_t h[8], const uint8_t *p, size_t n)
{
    const __m128i swap = _mm_set_epi64x(0x0c0d0e0f08090a0bll, 0x0405060700010203ll);
    __m128i t = _mm_shuffle_epi32(_mm_loadu_si128((const __m128i *)&h[0]), 0xb1);
    __m128i s1 = _mm_shuffle_epi32(_mm_loadu_si128((const __m128i *)&h[4]), 0x1b);
    __m128i s0 = _mm_alignr_epi8(t, s1, 8);
    s1 = _mm_blend_epi16(s1, t, 0xf0);
    for (; n; n--, p += 64) {
        __m128i abef = s0, cdgh = s1, w[4];
        for (int i = 0; i < 16; i++) {
            __m128i m;
            if (i < 4)
                m = w[i] = _mm_shuffle_epi8(_mm_loadu_si128((const __m128i *)(p + 16 * i)), swap);
            else
                m = w[i & 3] = _mm_sha256msg2_epu32(
                    _mm_add_epi32(_mm_sha256msg1_epu32(w[i & 3], w[(i + 1) & 3]),
                                  _mm_alignr_epi8(w[(i + 3) & 3], w[(i + 2) & 3], 4)),
                    w[(i + 3) & 3]);
            m = _mm_add_epi32(m, _mm_loadu_si128((const __m128i *)&K[4 * i]));
            s1 = _mm_sha256rnds2_epu32(s1, s0, m);
            s0 = _mm_sha256rnds2_epu32(s0, s1, _mm_shuffle_epi32(m, 0x0e));
        }
        s0 = _mm_add_epi32(s0, abef);
        s1 = _mm_add_epi32(s1, cdgh);
    }
    t = _mm_shuffle_epi32(s0, 0x1b);
    s1 = _mm_shuffle_epi32(s1, 0xb1);
    _mm_storeu_si128((__m128i *)&h[0], _mm_blend_epi16(t, s1, 0xf0));
    _mm_storeu_si128((__m128i *)&h[4], _mm_alignr_epi8(s1, t, 8));
}

static bool hw_sha(void)
{
    unsigned a, b, c, d;
    if (!__get_cpuid(1, &a, &b, &c, &d) || !(c & bit_SSSE3) || !(c & bit_SSE4_1))
        return false;
    return __get_cpuid_count(7, 0, &a, &b, &c, &d) && (b & bit_SHA);
}
#define HW_BLOCKS blocks_x86
#elif defined(__aarch64__) && (defined(__linux__) || defined(__APPLE__))
#include <arm_neon.h>
#if defined(__linux__)
#include <sys/auxv.h>
#else
#include <sys/sysctl.h>
#endif

__attribute__((target("sha2"))) static void blocks_arm(uint32_t h[8], const uint8_t *p, size_t n)
{
    uint32x4_t s0 = vld1q_u32(&h[0]), s1 = vld1q_u32(&h[4]);
    for (; n; n--, p += 64) {
        uint32x4_t abcd = s0, efgh = s1, w[4];
        for (int i = 0; i < 16; i++) {
            uint32x4_t m;
            if (i < 4)
                m = w[i] = vreinterpretq_u32_u8(vrev32q_u8(vld1q_u8(p + 16 * i)));
            else
                m = w[i & 3] = vsha256su1q_u32(vsha256su0q_u32(w[i & 3], w[(i + 1) & 3]), w[(i + 2) & 3],
                                               w[(i + 3) & 3]);
            m = vaddq_u32(m, vld1q_u32(&K[4 * i]));
            uint32x4_t a = s0;
            s0 = vsha256hq_u32(s0, s1, m);
            s1 = vsha256h2q_u32(s1, a, m);
        }
        s0 = vaddq_u32(s0, abcd);
        s1 = vaddq_u32(s1, efgh);
    }
    vst1q_u32(&h[0], s0);
    vst1q_u32(&h[4], s1);
}

static bool hw_sha(void)
{
#if defined(__linux__)
    return (getauxval(AT_HWCAP) & (1ul << 6)) != 0; /* HWCAP_SHA2 */
#else
    int v = 0;
    size_t len = sizeof v;
    return sysctlbyname("hw.optional.arm.FEAT_SHA256", &v, &len, NULL, 0) == 0 && v;
#endif
}
#define HW_BLOCKS blocks_arm
#endif

/** @brief Hashes n whole 64-byte blocks into h, on the CPU's SHA-256 instructions when it has them. */
static void blocks(uint32_t h[8], const uint8_t *p, size_t n)
{
#ifdef HW_BLOCKS
    /* First use can occur on a speculative thread. Cache only on this thread. */
    static _Thread_local int hw = -1;
    int v = hw;
    if (v < 0)
        hw = v = hw_sha();
    if (v) {
        HW_BLOCKS(h, p, n);
        return;
    }
#endif
    blocks_portable(h, p, n);
}

void rl_data_sha256_init(rl_data_sha256_state *s)
{
    static const uint32_t iv[8] = { 0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                                    0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19 };
    memcpy(s->h, iv, sizeof iv);
    s->len = 0;
    s->fill = 0;
}

void rl_data_sha256_add(rl_data_sha256_state *s, const uint8_t *p, size_t n)
{
    s->len += n;
    if (s->fill) {
        size_t take = 64 - s->fill < n ? 64 - s->fill : n;
        memcpy(s->buf + s->fill, p, take);
        s->fill += take;
        p += take;
        n -= take;
        if (s->fill < 64)
            return;
        blocks(s->h, s->buf, 1);
        s->fill = 0;
    }
    if (n >= 64) {
        blocks(s->h, p, n / 64);
        p += n / 64 * 64;
        n %= 64;
    }
    if (n)
        memcpy(s->buf, p, n);
    s->fill = n;
}

void rl_data_sha256_final(rl_data_sha256_state *s, uint8_t out[32])
{
    uint64_t bits = s->len * 8;
    uint8_t pad = 0x80;
    rl_data_sha256_add(s, &pad, 1);
    pad = 0;
    while (s->fill != 56)
        rl_data_sha256_add(s, &pad, 1);
    uint8_t l[8];
    for (int i = 0; i < 8; i++)
        l[i] = (uint8_t)(bits >> (56 - 8 * i));
    rl_data_sha256_add(s, l, 8);
    for (int i = 0; i < 32; i++)
        out[i] = (uint8_t)(s->h[i / 4] >> (24 - 8 * (i % 4)));
}

static void sha_hex(const uint8_t digest[32], char hex[65])
{
    for (size_t i = 0; i < 32; i++)
        snprintf(hex + 2 * i, 3, "%02x", (unsigned)digest[i]);
}

void rl_data_sha256(const void *data, size_t n, char hex[65])
{
    rl_data_sha256_state s;
    rl_data_sha256_init(&s);
    rl_data_sha256_add(&s, data, n);
    uint8_t digest[32];
    rl_data_sha256_final(&s, digest);
    sha_hex(digest, hex);
}

int rl_data_sha256_stream(const char *path, uint8_t out[32], uint64_t *size)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return -1;
    rl_data_sha256_state s;
    rl_data_sha256_init(&s);
    static _Thread_local uint8_t buf[1 << 16];
    size_t got;
    while ((got = fread(buf, 1, sizeof buf, f)) > 0)
        rl_data_sha256_add(&s, buf, got);
    int bad = ferror(f);
    fclose(f);
    if (bad)
        return -1;
    *size = s.len;
    rl_data_sha256_final(&s, out);
    return 0;
}

int rl_data_sha256_file(const char *path, char hex[65])
{
    uint8_t digest[32];
    uint64_t size;
    if (rl_data_sha256_stream(path, digest, &size))
        return -1;
    sha_hex(digest, hex);
    return 0;
}

static void note_bad(rl_data_report *r, const char *name, size_t nlen, const char *why)
{
    if (!r->bad++) {
        size_t n = nlen < sizeof r->first - 1 ? nlen : sizeof r->first - 1;
        memcpy(r->first, name, n);
        r->first[n] = 0;
        snprintf(r->why, sizeof r->why, "%s", why);
    }
}

int rl_data_check(const char *manifest, size_t len, const char *romfs, const char *dlc, bool hash, rl_data_report *out)
{
    memset(out, 0, sizeof *out);
    const char *p = manifest, *end = manifest + len;
    while (p < end) {
        const char *nl = memchr(p, '\n', (size_t)(end - p));
        const char *le = nl ? nl : end;
        size_t n = (size_t)(le - p);
        if (n && p[n - 1] == '\r')
            n--;
        if (n == 0 || p[0] == '#') {
            p = le + 1;
            continue;
        }
        char line[1024];
        if (n >= sizeof line)
            return -1;
        memcpy(line, p, n);
        line[n] = 0;
        p = le + 1;
        char *sp1 = strchr(line, ' ');
        char *sp2 = sp1 ? strchr(sp1 + 1, ' ') : NULL;
        if (!sp1 || !sp2 || sp2 - sp1 - 1 != 64)
            return -1;
        *sp1 = *sp2 = 0;
        char *stop;
        unsigned long long size = strtoull(line, &stop, 10);
        if (*stop)
            return -1;
        const char *hexw = sp1 + 1, *name = sp2 + 1;
        const char *root = NULL, *rel = NULL;
        bool whole = false;
        if (!strcmp(name, "romfs.img")) {
            root = romfs;
            whole = true;
        } else if (!strncmp(name, "romfs/", 6)) {
            root = romfs;
            rel = name + 6;
        } else if (!strncmp(name, "dlc/", 4)) {
            root = dlc;
            rel = name + 4;
        } else {
            return -1;
        }
        out->files++;
        out->bytes += size;
        char path[4096];
        struct stat st;
        int plen = !root ? 0
                   : whole ? snprintf(path, sizeof path, "%s", root)
                           : snprintf(path, sizeof path, "%s/%s", root, rel);
        if (!root || plen >= (int)sizeof path || stat(path, &st) != 0 || !S_ISREG(st.st_mode)) {
            note_bad(out, name, strlen(name), "missing");
            continue;
        }
        if ((unsigned long long)st.st_size != size) {
            char why[96];
            snprintf(why, sizeof why, "is %llu bytes, expected %llu", (unsigned long long)st.st_size, size);
            note_bad(out, name, strlen(name), why);
            continue;
        }
        if (hash) {
            char got[65];
            if (rl_data_sha256_file(path, got) != 0 || strcmp(got, hexw) != 0)
                note_bad(out, name, strlen(name), "contents differ");
        }
    }
    return out->bad ? 1 : 0;
}
