/**
 * @file relift-replay.c
 * @brief Replays a SimCoupe oracle trace (sim-run.sh) through relift's SAM
 * Coupe device layer (runtime/guests/samcoupe) and counts where relift
 * differs from the oracle: every memory and I/O wait state, every IN
 * value, every beeper edge (time and level) and every pixel of every
 * dumped frame.
 *
 * usage: relift-replay TRACE FRAMES [OFFSET [SKIP]]
 * Trace lines (T-states counted from a frame interrupt; SimCoupe's own
 * frame T-state follows on each line and is ignored here):
 *   m T ADDR WAIT   memory access starting at T and its wait states
 *   w T PORT WAIT   I/O access starting at T and its wait states
 *   o T PORT VALUE  OUT
 *   i T PORT VALUE  IN and the value read
 *   W T ADDR VALUE  memory write
 *   e T TYPE ...    a SimCoupe event (ignored)
 *   b T LEVEL       the beeper (port FE bit 4) changes to LEVEL at T
 *   f T W H         a W x H frame of SAM colour numbers ends (next in
 *                   FRAMES); the first SKIP frames (default 16), drawn while
 *                   the program still fills the screen, are read but not
 *                   compared, since relift draws a frame from the registers
 *                   and memory at its end
 * OFFSET (default 93568: a frame less the 68 lines and 128 T-states from
 * SimCoupe's frame interrupt to the first screen pixel) is added to every
 * T-state to put it on relift's clock, where T-state 0 is the first screen
 * pixel. The frame after an 'f' line is drawn with the flash phase that line
 * gives; since SimCoupe's flash count starts at its power-on, not at the
 * trace, whole frames are added to OFFSET to line relift's flash count up
 * with it (the fewest compared frames off phase; printed).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sam.h"

static uint64_t beeps[1u << 16];
static int beep_lv[1u << 16];
static unsigned n_beeps;

static void on_beep(void *user, uint64_t cycle, int level)
{
    (void)user;
    if (n_beeps < sizeof beeps / sizeof beeps[0]) {
        beeps[n_beeps] = cycle;
        beep_lv[n_beeps] = level;
    }
    n_beeps++;
}

static uint8_t colour_of(const uint8_t rgb[3])
{
    for (unsigned c = 0; c < 128; c++) {
        uint8_t x[3];
        rl_sam_colour((uint8_t)c, x);
        if (!memcmp(x, rgb, 3))
            return (uint8_t)c;
    }
    return 0xFF;
}

typedef struct {
    unsigned long n, diff, first_line;
    long first_t;
    unsigned first_want, first_got;
} stat;

static void count(stat *s, long t, unsigned want, unsigned got, unsigned long line)
{
    s->n++;
    if (want != got) {
        if (!s->diff) {
            s->first_t = t;
            s->first_want = want;
            s->first_got = got;
            s->first_line = line;
        }
        s->diff++;
    }
}

static void show(const char *name, const stat *s)
{
    printf("%s %lu differ %lu", name, s->n, s->diff);
    if (s->diff)
        printf(" first T %ld (trace line %lu) oracle %u relift %u", s->first_t, s->first_line, s->first_want,
               s->first_got);
    printf("\n");
}

int main(int argc, char **argv)
{
    if (argc < 3)
        return 2;
    FILE *tr = fopen(argv[1], "r"), *fr = fopen(argv[2], "rb");
    if (!tr || !fr)
        return 2;
    long off = argc > 3 ? atol(argv[3]) : 93568;
    unsigned skip = argc > 4 ? (unsigned)atoi(argv[4]) : 16u;
    static int phase[4096];
    static long fend[4096];
    unsigned nf = 0;
    char pl[256];
    while (fgets(pl, sizeof pl, tr) && nf < 4096) {
        char k;
        long t;
        unsigned w, h, fc;
        int ph = 0;
        if (sscanf(pl, " %c %ld %u %u %u %d", &k, &t, &w, &h, &fc, &ph) >= 4 && k == 'f') {
            phase[nf] = ph;
            fend[nf] = t;
            nf++;
        }
    }
    rewind(tr);
    long shift = 0, best = -1;
    for (long d = 0; d < 2 * (long)RL_SAM_FLASH_FRAMES; d++) {
        long bad = 0;
        for (unsigned i = skip > 0 ? skip : 1u; i < nf; i++) {
            long fi = (fend[i] - 1 + off) / (long)RL_SAM_FRAME_T + d;
            if ((int)((fi / (long)RL_SAM_FLASH_FRAMES) & 1) != phase[i - 1])
                bad++;
        }
        if (best < 0 || bad < best) {
            best = bad;
            shift = d;
        }
    }
    off += shift * (long)RL_SAM_FRAME_T;
    printf("flash shift %ld frames, %ld frames off phase\n", shift, best);
    rl_sam m;
    if (!rl_sam_init(&m, NULL, 0, 0x80000, 0))
        return 2;
    rl_sam_set_beeper(&m, on_beep, NULL);
    stat mw = {0}, iw = {0}, in[256], px = {0}, bp = {0};
    unsigned seen_beeps = 0;
    memset(in, 0, sizeof in);
    char ln[256];
    unsigned long line = 0;
    static uint8_t rgb[RL_SAM_FRAME_W * RL_SAM_FRAME_H * 3];
    static uint8_t sim[1024 * 512];
    unsigned frames = 0;
    while (fgets(ln, sizeof ln, tr)) {
        line++;
        char k;
        long t;
        unsigned a, v;
        if (sscanf(ln, " %c %ld %x %x", &k, &t, &a, &v) < 2)
            continue;
        uint64_t T = (uint64_t)(t + off);
        switch (k) {
        case 'm':
            sscanf(ln, " %c %ld %x %u", &k, &t, &a, &v);
            count(&mw, t, v, rl_sam_mem_wait(&m, (uint16_t)a, T), line);
            break;
        case 'w':
            sscanf(ln, " %c %ld %x %u", &k, &t, &a, &v);
            count(&iw, t, v, rl_sam_io_wait(&m, (uint16_t)a, T), line);
            break;
        case 'o':
            rl_sam_out(&m, (uint16_t)a, (uint8_t)v, T);
            break;
        case 'b':
            sscanf(ln, " %c %ld %u", &k, &t, &v);
            if (seen_beeps < n_beeps && seen_beeps < sizeof beeps / sizeof beeps[0])
                count(&bp, t, (unsigned)(T * 2u + v), (unsigned)(beeps[seen_beeps] * 2u + (unsigned)beep_lv[seen_beeps]),
                      line);
            else
                count(&bp, t, 1, 0, line);
            seen_beeps++;
            break;
        case 'W':
            rl_sam_write(&m, (uint16_t)a, (uint8_t)v, T);
            break;
        case 'i': {
            uint8_t got = rl_sam_in(&m, (uint16_t)a, T);
            unsigned slot = a & 0xFFu;
            if (slot == 0xF8u && (a & 0x100u))
                slot = 0xF7u;
            count(&in[slot], t, v, got, line);
            break;
        }
        case 'f': {
            unsigned w, h;
            sscanf(ln, " %c %ld %u %u", &k, &t, &w, &h);
            if ((size_t)w * h > sizeof sim || fread(sim, 1, (size_t)w * h, fr) != (size_t)w * h)
                return 2;
            rl_sam_catch_up(&m, T - 1u);
            rl_sam_render(&m, rgb, RL_SAM_FRAME_W * 3u, sizeof rgb);
            if (getenv("RELIFT_REPLAY_DUMP") && frames == skip) {
                FILE *d = fopen(getenv("RELIFT_REPLAY_DUMP"), "wb");
                for (unsigned y = 0; y < RL_SAM_FRAME_H && d; y++)
                    for (unsigned x = 0; x < RL_SAM_FRAME_W; x++)
                        fputc(colour_of(rgb + ((size_t)y * RL_SAM_FRAME_W + x) * 3u), d);
                if (d)
                    fclose(d);
            }
            for (unsigned y = 0; y < RL_SAM_FRAME_H; y++)
                for (unsigned x = 0; x < RL_SAM_FRAME_W && x < w; x++) {
                    unsigned sy = y + 24u;
                    if (sy >= h)
                        continue;
                    uint8_t want = sim[(size_t)sy * w + x];
                    uint8_t got = colour_of(rgb + ((size_t)y * RL_SAM_FRAME_W + x) * 3u);
                    if (frames >= skip)
                        count(&px, (long)frames * 100000 + (long)y * 1000 + x, want, got, line);
                }
            frames++;
            break;
        }
        default:
            break;
        }
    }
    printf("frames %u\n", frames);
    show("mem_waits", &mw);
    show("io_waits", &iw);
    show("pixels", &px);
    if (bp.n || n_beeps)
        printf("beeper_edges %lu differ %lu relift %u\n", bp.n, bp.diff + (n_beeps > seen_beeps ? n_beeps - seen_beeps : 0u),
               n_beeps);
    for (unsigned p = 0; p < 256; p++)
        if (in[p].n) {
            char name[32];
            snprintf(name, sizeof name, p == 0xF7u ? "in_hpen" : "in_%02x", p);
            show(name, &in[p]);
        }
    rl_sam_free(&m);
    return 0;
}
