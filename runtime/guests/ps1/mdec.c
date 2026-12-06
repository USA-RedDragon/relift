/**
 * @file mdec.c
 * @brief The MDEC (0x1F801820 command/data, 0x1F801824 status/control) and
 * its DMA channels 0 (in) and 1 (out) (psx-spx "Macroblock Decoder
 * (MDEC)").
 *
 * Sources: psx-spx for the registers, the commands, the block order (Cr,
 * Cb, Y1 to Y4; Y alone for mono), the zigzag order, the quant and scale
 * tables, the 9-bit clip before saturating to 8 bits, the output formats,
 * DMA1's re-ordering of colour macroblocks and the run-length format with
 * q_scale 0 storing without zigzag. psx-spx gives the arithmetic only
 * roughly ("the exact fixed point resolution for yuv_to_rgb is unknown",
 * "the results aren't perfect"). The fixed point here (coefficients with
 * one fraction bit made odd, each IDCT product dropping 7 bits, 13 bits
 * between passes, the colour factors with 3 fraction bits, 24-bit rounding
 * and 15-bit rounding at 3 fraction bits) is inferred from the ps1-tests
 * console captures, which it reproduces exactly: mdec/4bit (32 bytes),
 * mdec/8bit (64 bytes), mdec/step-by-step-log (512 words) and the VRAM of
 * mdec/frame in 15 bits (76,800 pixels) and 24 bits (115,200 halfwords,
 * 15 bits of each). The check/ MDEC oracle (Mednafen) rounds otherwise and
 * misses 10 of the 64 and 43 of the 512.
 */
#include "ps1_int.h"

#include <string.h>

/**
 * @brief FIFO sizes in words. inferred: psx-spx gives none. The ps1-tests
 * hardware log mdec/step-by-step-log has the CPU write 96 words before the
 * input reads full, with three 8x8 blocks (96 words) waiting to be read:
 * a 32-word input FIFO, a 64-word output FIFO and the block being
 * converted hold that. The oracle's 32-word output FIFO would drop input.
 */
enum { IN_CAP = 32, OUT_CAP = 64 };

#define ST_OUT_EMPTY (1u << 31)
#define ST_IN_FULL (1u << 30)
#define ST_BUSY (1u << 29)
#define ST_DREQ0 (1u << 28)
#define ST_DREQ1 (1u << 27)

/** @brief psx-spx zigzag[]: the coefficient index (row * 8 + column) of each run-length position. */
static const uint8_t ZAG[64] = {
    0,  1,  8,  16, 9,  2,  3,  10, 17, 24, 32, 25, 18, 11, 4,  5,  12, 19, 26, 33, 40, 48,
    41, 34, 27, 20, 13, 6,  7,  14, 21, 28, 35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23,
    30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63,
};

static int32_t s10(uint32_t v) { return (int32_t)((v & 0x3FFu) ^ 0x200u) - 0x200; }

/** @brief psx-spx y_to_mono's clip: keep 9 bits (signed), then saturate to -128..127. */
static int32_t clip9(int32_t v)
{
    v = (int32_t)((uint32_t)v << 23) >> 23;
    return v < -128 ? -128 : v > 127 ? 127 : v;
}

static int32_t clamp(int32_t v, int32_t lo, int32_t hi) { return v < lo ? lo : v > hi ? hi : v; }

static uint32_t in_free(const ps1_mdec *d) { return IN_CAP - d->in_n; }

static uint32_t depth(const ps1_mdec *d) { return (d->cmd >> 27) & 3u; }

static bool colour(const ps1_mdec *d) { return depth(d) >= 2; }

static bool dreq0(const ps1_mdec *d) { return (d->ctrl & (1u << 30)) && d->busy && d->remaining != 0xFFFFu && in_free(d) >= 0x20u; }

static bool dreq1(const ps1_mdec *d) { return (d->ctrl & (1u << 29)) && d->out_n >= 0x20u; }

/**
 * @brief The IDCT, pixel = S^T C S with S the scale table (row u, column
 * x) and C the coefficients (row v, column u): a first pass T[x][c] = sum
 * over u of C[u][c] * S[u][x], a second O[c][x] = sum over u of T[c][u] *
 * S[u][x]. The first pass takes the table's top 13 bits (psx-spx: "the
 * hardware does actually use only the upper 13bit"), the second its top
 * 12; every product drops its low 7 bits before the sum; the first pass's
 * sum drops 4 more bits, the second's 7, leaving one fraction bit that is
 * rounded up ((v + 1) >> 1); then the 9-bit clip and the saturation to 8
 * bits of psx-spx's y_to_mono.
 *
 * inferred: every shift and the rounding, from the ps1-tests console
 * captures (mdec/8bit, mdec/step-by-step-log, mdec/frame), all matched.
 */
static void idct(ps1_mdec *d, int8_t *dst)
{
    int32_t t[64];
    for (uint32_t c = 0; c < 8; c++)
        for (uint32_t x = 0; x < 8; x++) {
            int32_t sum = 0;
            for (uint32_t u = 0; u < 8; u++)
                sum += (d->coeff[u * 8 + c] * (d->scale[u * 8 + x] >> 3)) >> 7;
            t[x * 8 + c] = sum >> 4;
        }
    for (uint32_t c = 0; c < 8; c++)
        for (uint32_t x = 0; x < 8; x++) {
            int32_t sum = 0;
            for (uint32_t u = 0; u < 8; u++)
                sum += (t[c * 8 + u] * (d->scale[u * 8 + x] >> 4)) >> 7;
            dst[c * 8 + x] = (int8_t)clip9(((sum >> 7) + 1) >> 1);
        }
}

static void out_push(ps1_mdec *d, uint32_t w)
{
    d->pix[d->pix_n++] = w;
}

/**
 * @brief psx-spx yuv_to_rgb with 3 fraction bits: Y << 3 plus each factor
 * (1.402, -0.3437, -0.7143, 1.772 as 5744, -1408, -2928, 7264 over 4096)
 * times Cr or Cb, each product dropping its low 9 bits. Gives R, G, B
 * signed with 3 fraction bits.
 *
 * inferred: the factors' precision and the truncation, from the ps1-tests
 * console captures (mdec/step-by-step-log and mdec/frame, all matched).
 */
static void rgb(int32_t y, int32_t cb, int32_t cr, int32_t *c)
{
    int32_t ys = y * 8;
    c[0] = ys + ((5744 * cr) >> 9);
    c[1] = ys + ((-1408 * cb) >> 9) + ((-2928 * cr) >> 9);
    c[2] = ys + ((7264 * cb) >> 9);
}

/** @brief A 24-bit output byte: the component rounded to whole, the 9-bit clip and saturation, unsigned (inferred, mdec/frame 24-bit). */
static uint32_t byte24(int32_t v) { return (uint32_t)(clip9((v + 4) >> 3) ^ 0x80) & 0xFFu; }

/** @brief A 15-bit output component: (v + 80h * 8 + 32) >> 6 saturated to 0..31, rounding at the 3 fraction bits, not from the 8-bit value (inferred, mdec/step-by-step-log and mdec/frame 15-bit). */
static uint32_t comp15(int32_t v) { return (uint32_t)clamp((v + 1024 + 32) >> 6, 0, 31); }

/** @brief Converts the finished Y block (yb 0..3, or 0 for mono) to the command's output format into the pixel buffer. */
static void encode(ps1_mdec *d, uint32_t yb)
{
    bool sgn = (d->cmd >> 26) & 1u;
    uint8_t bytes[192];
    uint32_t nb = 0;
    d->pix_n = d->pix_r = 0;
    switch (depth(d)) {
    case 0:
        for (uint32_t i = 0; i < 64; i += 2) {
            uint8_t p0 = (uint8_t)clamp(d->y[i] + 8, -128, 127);
            uint8_t p1 = (uint8_t)clamp(d->y[i + 1] + 8, -128, 127);
            bytes[nb++] = (uint8_t)(((p0 >> 4) | (p1 & 0xF0u)) ^ (sgn ? 0 : 0x88));
        }
        break;
    case 1:
        for (uint32_t i = 0; i < 64; i++)
            bytes[nb++] = (uint8_t)((uint8_t)d->y[i] ^ (sgn ? 0 : 0x80));
        break;
    default:
        for (uint32_t py = 0; py < 8; py++)
            for (uint32_t px = 0; px < 8; px++) {
                uint32_t ci = ((py >> 1) + (yb & 2u) * 2u) * 8u + (px >> 1) + (yb & 1u) * 4u;
                int32_t c[3];
                rgb(d->y[py * 8 + px], d->cb[ci], d->cr[ci], c);
                if (depth(d) == 2) {
                    uint32_t x = sgn ? 0x80u : 0;
                    bytes[nb++] = (uint8_t)(byte24(c[0]) ^ x);
                    bytes[nb++] = (uint8_t)(byte24(c[1]) ^ x);
                    bytes[nb++] = (uint8_t)(byte24(c[2]) ^ x);
                } else {
                    uint32_t p = comp15(c[0]) | comp15(c[1]) << 5 | comp15(c[2]) << 10;
                    p ^= ((d->cmd >> 25) & 1u ? 0x8000u : 0) | (sgn ? 0x4210u : 0);
                    bytes[nb++] = (uint8_t)p;
                    bytes[nb++] = (uint8_t)(p >> 8);
                }
            }
        break;
    }
    for (uint32_t i = 0; i < nb; i += 4)
        out_push(d, (uint32_t)bytes[i] | (uint32_t)bytes[i + 1] << 8 | (uint32_t)bytes[i + 2] << 16 | (uint32_t)bytes[i + 3] << 24);
}

/**
 * @brief One run-length halfword of the current block (psx-spx
 * rl_decode_block): FE00h ends the block (or is padding before it starts);
 * the first halfword gives q_scale and the DC value; each later one skips
 * zero coefficients and gives the next value. q_scale 0 stores in
 * run-length order without zigzag and doubles each value (psx-spx).
 *
 * inferred: the fixed point, from the ps1-tests console captures: a value
 * is kept with one fraction bit, v * q * 2 for the DC term (no q_scale,
 * psx-spx's "(?)") and (v * q * q_scale) >> 2 for the others, an even
 * nonzero result moved one step toward zero (odd, as MPEG-1's mismatch
 * control), saturated to 12 bits.
 */
static bool rl_halfword(ps1_mdec *d, uint32_t h)
{
    uint32_t qt = colour(d) && d->blk < 2 ? 1u : 0u;
    if (d->k == 0) {
        if (h == 0xFE00u)
            return false;
        memset(d->coeff, 0, sizeof d->coeff);
        d->qscale = h >> 10;
    } else if (h == 0xFE00u) {
        d->k = 64;
    } else {
        d->k += h >> 10;
    }
    if (d->k < 64) {
        int32_t v = s10(h);
        int32_t t;
        if (d->qscale == 0) {
            t = v * 2;
        } else {
            t = d->k == 0 ? v * d->qt[qt][0] * 2 : (v * (int32_t)(d->qscale * d->qt[qt][d->k])) >> 2;
            if (t && !(t & 1))
                t += t < 0 ? 1 : -1;
        }
        d->coeff[d->qscale == 0 ? d->k : ZAG[d->k]] = clamp(t, -0x800, 0x7FF);
        d->k++;
        if (d->k < 64)
            return false;
    }
    d->k = 0;
    if (!colour(d)) {
        idct(d, d->y);
        encode(d, 0);
        return true;
    }
    if (d->blk == 0) {
        idct(d, d->cr);
    } else if (d->blk == 1) {
        idct(d, d->cb);
    } else {
        idct(d, d->y);
        encode(d, d->blk - 2u);
    }
    d->blk = d->blk == 5 ? 0 : d->blk + 1u;
    return d->pix_n != 0;
}

static uint32_t in_pop(ps1_mdec *d)
{
    uint32_t w = d->in[d->in_r];
    d->in_r = (d->in_r + 1u) % IN_CAP;
    d->in_n--;
    return w;
}

static void out_put(ps1_mdec *d, uint32_t w)
{
    d->out[(d->out_r + d->out_n) % OUT_CAP] = w;
    d->out_n++;
}

/** @brief Moves pixels into the output FIFO and takes input words while the pixel buffer is empty, until something blocks. */
static void run(rl_ps1 *m)
{
    ps1_mdec *d = &m->mdec;
    for (;;) {
        while (d->pix_r < d->pix_n && d->out_n < OUT_CAP)
            out_put(d, d->pix[d->pix_r++]);
        if (d->pix_r < d->pix_n || !d->in_n)
            break;
        if (!d->busy) {
            d->cmd = in_pop(d);
            if (d->trace)
                d->trace(d->trace_user, 0, d->cmd, 0);
            uint32_t op = d->cmd >> 29;
            d->busy = op >= 1 && op <= 3;
            d->widx = 0;
            if (op == 1) {
                d->remaining = (d->cmd - 1u) & 0xFFFFu;
                d->out_n = d->out_r = 0;
                d->pix_n = d->pix_r = 0;
                d->k = 0;
                d->blk = colour(d) ? 0 : 2;
                d->dma_n = 0;
            } else if (op == 2) {
                d->remaining = (d->cmd & 1u) ? 31u : 15u;
            } else if (op == 3) {
                d->remaining = 31u;
            } else {
                d->remaining = d->cmd & 0xFFFFu;
            }
            continue;
        }
        uint32_t w = in_pop(d);
        uint32_t op = d->cmd >> 29;
        if (op == 1) {
            rl_halfword(d, w & 0xFFFFu);
            rl_halfword(d, w >> 16);
        } else if (op == 2) {
            for (uint32_t i = 0; i < 4; i++, d->widx++)
                d->qt[(d->widx >> 6) & 1u][d->widx & 63u] = (uint8_t)(w >> (8 * i));
        } else {
            for (uint32_t i = 0; i < 2; i++, d->widx++)
                d->scale[d->widx & 63u] = (int16_t)(uint16_t)(w >> (16 * i));
        }
        d->remaining = (d->remaining - 1u) & 0xFFFFu;
        if (d->remaining == 0xFFFFu)
            d->busy = false;
    }
    if (dreq0(d))
        ps1_dma_request(m, 0);
    if (dreq1(d))
        ps1_dma_request(m, 1);
}

static void reset(ps1_mdec *d)
{
    d->in_n = d->in_r = d->out_n = d->out_r = 0;
    d->pix_n = d->pix_r = 0;
    d->busy = false;
    d->cmd = 0;
    d->remaining = 0;
    d->k = 0;
    d->blk = 0;
    d->qscale = 0;
    d->widx = 0;
    d->dma_n = 0;
}

/**
 * @brief The status word (psx-spx MDEC1).
 *
 * inferred: Current Block (bits 16-18) reads 4 after reset and for a mono
 * command; for a colour one the block being decoded (0..3 Y1..Y4, 4 Cr, 5
 * Cb). psx-spx's "the current output block" while the output FIFO holds
 * data is not modelled; the hardware log (mdec/step-by-step-log) is
 * matched in its data words, not in these bits.
 */
static uint32_t status(const ps1_mdec *d)
{
    uint32_t v = 0;
    if (!d->out_n)
        v |= ST_OUT_EMPTY;
    if (!in_free(d))
        v |= ST_IN_FULL;
    if (d->busy || d->pix_r < d->pix_n)
        v |= ST_BUSY;
    if (dreq0(d))
        v |= ST_DREQ0;
    if (dreq1(d))
        v |= ST_DREQ1;
    v |= ((d->cmd >> 25) & 0xFu) << 23;
    uint32_t blk = 4;
    if (d->busy && (d->cmd >> 29) == 1 && colour(d))
        blk = d->blk < 2 ? d->blk + 4u : d->blk - 2u;
    return v | blk << 16 | d->remaining;
}

static uint32_t data_read(ps1_mdec *d)
{
    if (!d->out_n)
        return 0;
    uint32_t w = d->out[d->out_r];
    d->out_r = (d->out_r + 1u) % OUT_CAP;
    d->out_n--;
    return w;
}

static int32_t dma_out_offset(void *user);

uint32_t ps1_mdec_read(rl_ps1 *m, uint32_t paddr)
{
    ps1_mdec *d = &m->mdec;
    if (paddr & 4u)
        return status(d);
    bool had = d->out_n != 0;
    uint32_t w = data_read(d);
    if (had && d->trace)
        d->trace(d->trace_user, 1, w, 0);
    run(m);
    return w;
}

void ps1_mdec_write(rl_ps1 *m, uint32_t paddr, uint32_t value)
{
    ps1_mdec *d = &m->mdec;
    if (paddr & 4u) {
        if (value & 0x80000000u)
            reset(d);
        d->ctrl = value & 0x7FFFFFFFu;
        run(m);
        return;
    }
    if (d->in_n < IN_CAP) {
        d->in[(d->in_r + d->in_n) % IN_CAP] = value;
        d->in_n++;
    }
    run(m);
}

static void dma_in(void *user, uint32_t word) { ps1_mdec_write(user, 0, word); }

static uint32_t dma_in_read(void *user)
{
    (void)user;
    return 0;
}

static bool dma_in_ready(void *user) { return dreq0(&((rl_ps1 *)user)->mdec); }

static void dma_out_write(void *user, uint32_t word)
{
    (void)user;
    (void)word;
}

static uint32_t dma_out(void *user)
{
    rl_ps1 *m = user;
    ps1_mdec *d = &m->mdec;
    uint32_t n = d->dma_n++;
    bool had = d->out_n != 0;
    uint32_t w = data_read(d);
    d->dma_last = n;
    if (had && d->trace)
        d->trace(d->trace_user, 2, w, dma_out_offset(user));
    run(m);
    return w;
}

/**
 * @brief Where DMA1 puts the word just read, in words from where the
 * transfer's address has reached: a colour macroblock comes out as Y1, Y2,
 * Y3, Y4, each 8 rows of W words (4 at 15 bits, 6 at 24), and lands as a
 * 16x16 picture of 2W words a row (psx-spx: DMA1 "is doing the
 * re-ordering automatically"); mono output is not moved.
 */
static int32_t dma_out_offset(void *user)
{
    const ps1_mdec *d = &((rl_ps1 *)user)->mdec;
    if (!colour(d))
        return 0;
    uint32_t w = depth(d) == 2 ? 6u : 4u;
    uint32_t n = d->dma_last % (32u * w);
    uint32_t blk = n / (8u * w), r = (n / w) % 8u, c = n % w;
    uint32_t dst = (blk >> 1) * 16u * w + r * 2u * w + (blk & 1u) * w + c;
    return (int32_t)dst - (int32_t)n;
}

static bool dma_out_ready(void *user) { return dreq1(&((rl_ps1 *)user)->mdec); }

void ps1_mdec_reset(rl_ps1 *m)
{
    ps1_mdec *d = &m->mdec;
    void (*t)(void *, uint32_t, uint32_t, int32_t) = d->trace;
    void *u = d->trace_user;
    memset(d, 0, sizeof *d);
    d->trace = t;
    d->trace_user = u;
}

void ps1_mdec_attach(rl_ps1 *m)
{
    rl_ps1_dma_port in = {dma_in, dma_in_read, m, dma_in_ready, NULL};
    rl_ps1_set_dma_port(m, 0, &in);
    rl_ps1_dma_port out = {dma_out_write, dma_out, m, dma_out_ready, dma_out_offset};
    rl_ps1_set_dma_port(m, 1, &out);
}

void rl_ps1_set_mdec_trace(rl_ps1 *m, void (*trace)(void *user, uint32_t kind, uint32_t word, int32_t offset), void *user)
{
    m->mdec.trace = trace;
    m->mdec.trace_user = user;
}
