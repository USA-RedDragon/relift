/**
 * @file test_mdec.c
 * @brief The MDEC against the ps1-tests console captures, when
 * RELIFT_PS1_TESTS names a ps1-tests checkout (else each test notes the
 * skip): mdec/4bit and mdec/8bit (one block, the bytes read by DMA1), and
 * mdec/step-by-step-log (a 15-bit colour decode fed and read by the CPU a
 * word at a time, every word read compared), and mdec/frame (the 320x240
 * picture in 15 and 24 bits, read by the CPU and by DMA1, against the
 * console's VRAM captures). The
 * tables and streams come from the checkout's sources (common/mdec.cpp,
 * heart.h, symbols.h, sunset.h).
 */
#include "runner.h"

#include "ps1.h"
#include "png.h"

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

TEST(mdec_8bit_block_matches_hardware)
{
    long bad = one_block("8bit", 1, 0x40);
    if (bad < 0) {
        printf("  skip: RELIFT_PS1_TESTS not set or incomplete\n");
        return;
    }
    printf("  mdec/8bit: 64 bytes, %ld differ\n", bad);
    CHECK_EQ(bad, 0);
}

/**
 * @brief mdec/step-by-step-log: replays the log's MDEC_DATA writes and
 * reads in its order and compares every word read (512) and every status
 * word the program printed before each step (777).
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
    long reads = 0, bad = 0, stats = 0, bad_stat = 0;
    for (const char *p = log; *p;) {
        unsigned v;
        if (sscanf(p, "==== MDEC_STATUS: 0x%x", &v) == 1) {
            uint32_t s = rd(m, MDEC1);
            stats++;
            if (s != v && bad_stat < 8)
                printf("  status %ld (after %ld reads): got %08x console %08x\n", stats - 1, reads, s, v);
            if (s != v)
                bad_stat++;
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
    printf("  mdec/step-by-step-log: %ld words read, %ld differ; %ld status reads, %ld differ\n", reads, bad, stats, bad_stat);
    CHECK_EQ(reads, 512);
    CHECK_EQ(bad, 0);
    CHECK_EQ(stats, 777);
    CHECK_EQ(bad_stat, 0);
    rl_ps1_destroy(m);
    free(log);
}

/** @brief Reads the whole file rel under the checkout, or NULL; *n gets its size. */
static uint8_t *slurp_bin(const char *rel, long *n)
{
    char *s = slurp(rel);
    if (!s)
        return NULL;
    const char *root = getenv("RELIFT_PS1_TESTS");
    char path[1024];
    snprintf(path, sizeof path, "%s/%s", root, rel);
    FILE *f = fopen(path, "rb");
    if (!f) {
        free(s);
        return NULL;
    }
    fseek(f, 0, SEEK_END);
    *n = ftell(f);
    fclose(f);
    return (uint8_t *)s;
}

/**
 * @brief mdec/frame: decodes sunset.mdec (320x240, 300 colour macroblocks)
 * at depth (3 for 15 bits, 2 for 24) and lays each 16-pixel column of
 * macroblocks into VRAM as the program does (24 bits: 24 halfwords a
 * column), then compares the 15 bits of every halfword in the frame with
 * the console's VRAM capture vram-<bits>bit.png; returns the differing
 * halfwords, or -1 to skip.
 */
static long frame(uint32_t depth, const char *png, uint32_t *total)
{
    char *h = slurp("mdec/frame/sunset.h");
    long pn = 0;
    uint8_t *pd = slurp_bin(png, &pn);
    rl_ps1 *m = machine();
    long bad = -1;
    static int32_t s[0x40000];
    uint32_t ns = h ? array(h, "sunset_mdec", s, 0x40000) : 0;
    uint32_t w = 0, hh = 0;
    uint8_t *px = pd ? rl_png_read_rgba(pd, (size_t)pn, &w, &hh) : NULL;
    if (m && ns && px && w == 1024 && hh == 512) {
        static uint16_t vram[512][1024];
        memset(vram, 0, sizeof vram);
        uint32_t cw = depth == 2 ? 24u : 16u;
        uint32_t mbw = depth == 2 ? 192u : 128u;
        wr(m, MDEC0, 1u << 29 | depth << 27 | (ns / 4u));
        uint32_t in = 0;
        static uint32_t mb[192];
        for (uint32_t k = 0; k < 300; k++) {
            uint32_t got = 0;
            while (got < mbw) {
                if (!(rd(m, MDEC1) & 0x80000000u)) {
                    mb[got++] = rd(m, MDEC0);
                } else if (in < ns) {
                    wr(m, MDEC0, (uint32_t)(s[in] & 0xFF) | (uint32_t)(s[in + 1] & 0xFF) << 8 | (uint32_t)(s[in + 2] & 0xFF) << 16 | (uint32_t)(s[in + 3] & 0xFF) << 24);
                    in += 4;
                } else {
                    break;
                }
            }
            uint32_t col = k / 15, row = k % 15;
            const uint16_t *hw16 = (const uint16_t *)mb;
            uint32_t bw = cw / 2;
            for (uint32_t yb = 0; yb < 4; yb++)
                for (uint32_t py = 0; py < 8; py++)
                    for (uint32_t i = 0; i < bw; i++) {
                        uint32_t y = row * 16 + (yb >> 1) * 8 + py;
                        uint32_t x = col * cw + (yb & 1) * bw + i;
                        vram[y][x] = hw16[(yb * 8 + py) * bw + i];
                    }
        }
        bad = 0;
        *total = 0;
        for (uint32_t y = 0; y < 240; y++)
            for (uint32_t x = 0; x < 20 * cw; x++) {
                const uint8_t *p = px + (y * 1024u + x) * 4u;
                uint32_t want = (uint32_t)(p[0] >> 3) | (uint32_t)(p[1] >> 3) << 5 | (uint32_t)(p[2] >> 3) << 10;
                (*total)++;
                if ((vram[y][x] & 0x7FFFu) != want) {
                    if (bad < 6)
                        printf("  (%u,%u) got %04x want %04x\n", x, y, vram[y][x] & 0x7FFFu, want);
                    bad++;
                }
            }
    }
    if (m)
        rl_ps1_destroy(m);
    free(h);
    free(pd);
    free(px);
    return bad;
}

TEST(mdec_frame_15bit_matches_hardware_vram)
{
    uint32_t total = 0;
    long bad = frame(3, "mdec/frame/vram-15bit.png", &total);
    if (bad < 0) {
        printf("  skip: RELIFT_PS1_TESTS not set or incomplete\n");
        return;
    }
    printf("  mdec/frame 15-bit: %u pixels, %ld differ\n", total, bad);
    CHECK_EQ(total, 76800u);
    CHECK_EQ(bad, 0);
}

TEST(mdec_frame_24bit_matches_hardware_vram)
{
    uint32_t total = 0;
    long bad = frame(2, "mdec/frame/vram-24bit.png", &total);
    if (bad < 0) {
        printf("  skip: RELIFT_PS1_TESTS not set or incomplete\n");
        return;
    }
    printf("  mdec/frame 24-bit: %u halfwords, %ld differ\n", total, bad);
    CHECK_EQ(total, 115200u);
    CHECK_EQ(bad, 0);
}

/**
 * @brief mdec/frame with DMA0 feeding the MDEC and DMA1 reading it in
 * 20h-word blocks into RAM, as the console's 15bit-dma and 24bit-dma
 * builds do: DMA1 lays each macroblock out as 16 rows of pixels, and the
 * frame is compared with the same console VRAM capture; returns the
 * differing halfwords, or -1 to skip.
 */
static long frame_dma(uint32_t depth, const char *png, uint32_t *total)
{
    char *h = slurp("mdec/frame/sunset.h");
    long pn = 0;
    uint8_t *pd = slurp_bin(png, &pn);
    rl_ps1 *m = machine();
    long bad = -1;
    static int32_t s[0x40000];
    uint32_t ns = h ? array(h, "sunset_mdec", s, 0x40000) : 0;
    uint32_t w = 0, hh = 0;
    uint8_t *px = pd ? rl_png_read_rgba(pd, (size_t)pn, &w, &hh) : NULL;
    if (m && ns && ns % 128u == 0 && px && w == 1024 && hh == 512) {
        uint8_t *ram = rl_ps1_ram(m);
        const uint32_t src = 0x10000u, dst = 0x80000u;
        for (uint32_t i = 0; i < ns; i++)
            ram[src + i] = (uint8_t)s[i];
        uint32_t cw = depth == 2 ? 24u : 16u;
        uint32_t mbw = depth == 2 ? 192u : 128u;
        wr(m, MDEC0, 1u << 29 | depth << 27 | (ns / 4u));
        wr(m, 0x1F8010F0u, 0x07654321u | 0x88u);
        wr(m, 0x1F801090u, dst);
        wr(m, 0x1F801094u, 0x20u | (300u * mbw / 0x20u) << 16);
        wr(m, 0x1F801098u, 0x01000200u);
        wr(m, 0x1F801080u, src);
        wr(m, 0x1F801084u, 0x20u | (ns / 4u / 0x20u) << 16);
        wr(m, 0x1F801088u, 0x01000201u);
        bad = 0;
        *total = 0;
        for (uint32_t k = 0; k < 300; k++) {
            const uint16_t *mb = (const uint16_t *)(ram + dst + k * mbw * 4u);
            uint32_t col = k / 15, row = k % 15;
            for (uint32_t y = 0; y < 16; y++)
                for (uint32_t i = 0; i < cw; i++) {
                    const uint8_t *p = px + ((row * 16 + y) * 1024u + col * cw + i) * 4u;
                    uint32_t want = (uint32_t)(p[0] >> 3) | (uint32_t)(p[1] >> 3) << 5 | (uint32_t)(p[2] >> 3) << 10;
                    uint32_t got = mb[y * cw + i] & 0x7FFFu;
                    (*total)++;
                    if (got != want) {
                        if (bad < 6)
                            printf("  mb %u (%u,%u) got %04x want %04x\n", k, i, y, got, want);
                        bad++;
                    }
                }
        }
    }
    if (m)
        rl_ps1_destroy(m);
    free(h);
    free(pd);
    free(px);
    return bad;
}

TEST(mdec_frame_15bit_by_dma_matches_hardware_vram)
{
    uint32_t total = 0;
    long bad = frame_dma(3, "mdec/frame/vram-15bit.png", &total);
    if (bad < 0) {
        printf("  skip: RELIFT_PS1_TESTS not set or incomplete\n");
        return;
    }
    printf("  mdec/frame 15-bit by DMA: %u pixels, %ld differ\n", total, bad);
    CHECK_EQ(total, 76800u);
    CHECK_EQ(bad, 0);
}

TEST(mdec_frame_24bit_by_dma_matches_hardware_vram)
{
    uint32_t total = 0;
    long bad = frame_dma(2, "mdec/frame/vram-24bit.png", &total);
    if (bad < 0) {
        printf("  skip: RELIFT_PS1_TESTS not set or incomplete\n");
        return;
    }
    printf("  mdec/frame 24-bit by DMA: %u halfwords, %ld differ\n", total, bad);
    CHECK_EQ(total, 115200u);
    CHECK_EQ(bad, 0);
}
