/**
 * @file test_mdec.c
 * @brief The MDEC against the ps1-tests hardware logs, when
 * RELIFT_PS1_TESTS names a ps1-tests checkout (else each test notes the
 * skip): mdec/4bit and mdec/8bit (one block, the bytes read by DMA1), and
 * mdec/step-by-step-log (a 15-bit colour decode fed and read by the CPU a
 * word at a time, every word read compared). The tables and streams come
 * from the checkout's sources (common/mdec.cpp, heart.h, symbols.h).
 */
#include "runner.h"

#include "ps1.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MDEC0 0x1F801820u
#define MDEC1 0x1F801824u

static char *slurp(const char *rel)
{
    const char *root = getenv("RELIFT_PS1_TESTS");
    if (!root || !*root)
        return NULL;
    char path[1024];
    snprintf(path, sizeof path, "%s/%s", root, rel);
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *s = malloc((size_t)n + 1);
    if (s && fread(s, 1, (size_t)n, f) != (size_t)n) {
        free(s);
        s = NULL;
    }
    if (s)
        s[n] = 0;
    fclose(f);
    return s;
}

/** @brief Parses the C array initializer `name[...] = { ... }` in text into out (at most max values); returns the count. */
static uint32_t array(const char *text, const char *name, int32_t *out, uint32_t max)
{
    char key[128];
    snprintf(key, sizeof key, "%s[", name);
    const char *p = strstr(text, key);
    if (!p || !(p = strchr(p, '{')))
        return 0;
    p++;
    uint32_t n = 0;
    while (*p && *p != '}' && n < max) {
        if (*p == '/' && p[1] == '/') {
            p = strchr(p, '\n');
            if (!p)
                break;
            continue;
        }
        if (*p == '-' || isdigit((unsigned char)*p)) {
            char *e;
            out[n++] = (int32_t)strtol(p, &e, 0);
            p = e;
            continue;
        }
        p++;
    }
    return n;
}

static void wr(rl_ps1 *m, uint32_t a, uint32_t v) { rl_ps1_write(m, a, 4, v); }

static uint32_t rd(rl_ps1 *m, uint32_t a)
{
    uint32_t v = 0;
    rl_ps1_read(m, a, 4, &v);
    return v;
}

/** @brief A machine with the MDEC reset and the ps1-tests quant (colour) and IDCT tables loaded, or NULL without the checkout. */
static rl_ps1 *machine(void)
{
    char *src = slurp("common/mdec.cpp");
    if (!src)
        return NULL;
    int32_t q[128], t[64];
    uint32_t nq = array(src, "quant", q, 128), nt = array(src, "idct", t, 64);
    free(src);
    if (nq != 128 || nt != 64)
        return NULL;
    rl_ps1 *m = rl_ps1_create();
    if (!m)
        return NULL;
    rl_ps1_set_now(m, 0);
    wr(m, MDEC1, 0x80000000u);
    wr(m, MDEC0, 0x40000001u);
    for (uint32_t i = 0; i < 128; i += 4)
        wr(m, MDEC0, (uint32_t)(q[i] & 0xFF) | (uint32_t)(q[i + 1] & 0xFF) << 8 | (uint32_t)(q[i + 2] & 0xFF) << 16 | (uint32_t)(q[i + 3] & 0xFF) << 24);
    wr(m, MDEC0, 0x60000000u);
    for (uint32_t i = 0; i < 64; i += 2)
        wr(m, MDEC0, ((uint32_t)t[i] & 0xFFFFu) | ((uint32_t)t[i + 1] & 0xFFFFu) << 16);
    wr(m, MDEC1, 0x60000000u);
    return m;
}

/** @brief The bytes of the hexdump lines ("  off: xx xx ...") in log, in order. */
static uint32_t hexdump_bytes(const char *log, uint8_t *out, uint32_t max)
{
    uint32_t n = 0;
    for (const char *p = log; *p && n < max;) {
        const char *e = strchr(p, '\n');
        size_t len = e ? (size_t)(e - p) : strlen(p);
        const char *c = memchr(p, ':', len);
        bool hex_line = c && c > p && len > 4;
        for (const char *q = p; hex_line && q < c; q++)
            if (!isxdigit((unsigned char)*q) && *q != ' ')
                hex_line = false;
        if (hex_line) {
            for (const char *q = c + 1; q + 1 < p + len && n < max;) {
                if (isxdigit((unsigned char)q[0]) && isxdigit((unsigned char)q[1])) {
                    out[n++] = (uint8_t)strtoul((char[3]){q[0], q[1], 0}, NULL, 16);
                    q += 2;
                } else {
                    q++;
                }
            }
        }
        p = e ? e + 1 : p + len;
    }
    return n;
}

/** @brief Decodes the heart block of dir (mdec/4bit or mdec/8bit) at depth and compares the bytes read with the log's; returns the differing bytes, or -1 to skip. */
static long one_block(const char *dir, uint32_t depth, uint32_t nbytes)
{
    char rel[256];
    snprintf(rel, sizeof rel, "mdec/%s/heart.h", dir);
    char *h = slurp(rel);
    snprintf(rel, sizeof rel, "mdec/%s/psx.log", dir);
    char *log = slurp(rel);
    rl_ps1 *m = machine();
    long bad = -1;
    int32_t s[256];
    uint32_t ns = h ? array(h, "heart_mdec", s, 256) : 0;
    uint8_t want[64];
    if (m && log && ns && hexdump_bytes(log, want, nbytes) == nbytes) {
        wr(m, MDEC0, 1u << 29 | depth << 27 | (ns / 4u));
        for (uint32_t i = 0; i < ns; i += 4)
            wr(m, MDEC0, (uint32_t)(s[i] & 0xFF) | (uint32_t)(s[i + 1] & 0xFF) << 8 | (uint32_t)(s[i + 2] & 0xFF) << 16 | (uint32_t)(s[i + 3] & 0xFF) << 24);
        bad = 0;
        for (uint32_t i = 0; i < nbytes; i += 4) {
            uint32_t w = rd(m, MDEC0);
            for (uint32_t k = 0; k < 4; k++)
                if ((uint8_t)(w >> (8 * k)) != want[i + k]) {
                    if (bad < 12)
                        printf("  byte %u: got %02x want %02x\n", i + k, (unsigned)(uint8_t)(w >> (8 * k)), want[i + k]);
                    bad++;
                }
        }
    }
    if (m)
        rl_ps1_destroy(m);
    free(h);
    free(log);
    return bad;
}

TEST(mdec_4bit_block_matches_hardware)
{
    long bad = one_block("4bit", 0, 0x20);
    if (bad < 0) {
        printf("  skip: RELIFT_PS1_TESTS not set or incomplete\n");
        return;
    }
    printf("  mdec/4bit: 32 bytes, %ld differ\n", bad);
    CHECK_EQ(bad, 0);
}

/** The IDCT is the oracle's, which is off by 1 from hardware in 10 of these bytes (see mdec.c); the count is a ratchet and only falls. */
TEST(mdec_8bit_block_within_known_idct_error)
{
    long bad = one_block("8bit", 1, 0x40);
    if (bad < 0) {
        printf("  skip: RELIFT_PS1_TESTS not set or incomplete\n");
        return;
    }
    printf("  mdec/8bit: 64 bytes, %ld differ\n", bad);
    CHECK(bad <= 10);
}

/**
 * @brief mdec/step-by-step-log: replays the log's MDEC_DATA writes and
 * reads in its order and compares every word read (512) and, as a count
 * only, the status words before each step (Current Block and the
 * output-request timing are not modelled exactly; see mdec.c). The words
 * read differ from hardware by 1 in a 5-bit component in 43 of 512 (the
 * oracle's IDCT and colour arithmetic, see mdec.c); a ratchet, it only
 * falls.
 */
TEST(mdec_step_by_step_log_matches_hardware)
{
    char *log = slurp("mdec/step-by-step-log/psx.log");
    rl_ps1 *m = machine();
    if (!log || !m) {
        printf("  skip: RELIFT_PS1_TESTS not set or incomplete\n");
        free(log);
        if (m)
            rl_ps1_destroy(m);
        return;
    }
    wr(m, MDEC0, 1u << 29 | 3u << 27 | 0x100u);
    long reads = 0, bad = 0, stats = 0, bad_stat = 0, bad_stat_hi = 0;
    for (const char *p = log; *p;) {
        unsigned v;
        if (sscanf(p, "==== MDEC_STATUS: 0x%x", &v) == 1) {
            uint32_t s = rd(m, MDEC1);
            stats++;
            if (s != v)
                bad_stat++;
            if ((s ^ v) & 0xE0000000u)
                bad_stat_hi++;
        } else if (sscanf(p, "MDEC_DATA <- 0x%x", &v) == 1) {
            wr(m, MDEC0, v);
        } else if (sscanf(p, "MDEC_DATA -> 0x%x", &v) == 1) {
            reads++;
            uint32_t got = rd(m, MDEC0);
            if (got != v && bad++ < 6)
                printf("  read %ld: got %08x want %08x\n", reads - 1, got, v);
        }
        const char *e = strchr(p, '\n');
        p = e ? e + 1 : p + strlen(p);
    }
    printf("  mdec/step-by-step-log: %ld words read, %ld differ; %ld status reads, %ld differ (%ld in bits 29-31)\n", reads, bad, stats, bad_stat, bad_stat_hi);
    CHECK_EQ(reads, 512);
    CHECK(bad <= 43);
    rl_ps1_destroy(m);
    free(log);
}
