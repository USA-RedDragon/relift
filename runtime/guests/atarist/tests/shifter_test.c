/**
 * @file shifter_test.c
 * @brief The Shifter against Hatari 2.6.1 (unmodified) screenshots of
 * synthetic programs: a frame whose colour 0 is rewritten every 24 clocks
 * over a fixed bitplane pattern, in 50 Hz low, 60 Hz low and 50 Hz medium
 * resolution, must give the CRC32 of Hatari's frame (as 12-bit levels, the
 * rows Hatari draws). The write times are Hatari's bus cycles; the frame
 * starts 64 clocks before the VBL. The same frames again through the whole
 * machine: the program's register writes at Hatari's bus cycles from reset,
 * the GLUE's lines and the MMU's counter feeding the Shifter. Also: monochrome pixels, frame swap,
 * pending writes carried past the line end and save and load.
 */
#include <string.h>

#include "crc32.h"
#include "runner.h"
#include "shifter.h"
#include "st.h"

typedef struct shot_run {
    unsigned n, delta;
} shot_run;

typedef struct shot_case {
    unsigned mode, line, lines, first, rows;
    uint16_t pal[16];
    unsigned start, index;
    const shot_run *runs;
    unsigned nruns;
    uint32_t crc;
} shot_case;

static const shot_run runs_t50[] = {{23, 24}, {1, 52}, {511, 24}, {1, 52}, {511, 24}, {1, 52}, {511, 24}, {1, 52}, {511, 24}, {1, 52}, {511, 24}, {1, 52}, {511, 24}, {1, 52}, {511, 24}, {1, 52}, {511, 24}, {1, 52}, {511, 24}, {1, 52}, {511, 24}, {1, 52}, {511, 24}, {1, 52}, {511, 24}, {1, 52}, {494, 24}};
static const shot_case case_t50 = {0, 512, 313, 63, 276, {0x747U, 0x133U, 0x266U, 0x351U, 0x444U, 0x577U, 0x632U, 0x705U, 0x110U, 0x223U, 0x376U, 0x431U, 0x564U, 0x617U, 0x702U, 0x175U}, 0, 488, runs_t50, 27, 0xd34abfbdU};
static const shot_run runs_t60[] = {{319, 24}, {1, 52}, {511, 24}, {1, 52}, {511, 24}, {1, 52}, {511, 24}, {1, 52}, {511, 24}, {1, 52}, {511, 24}, {1, 52}, {511, 24}, {1, 52}, {511, 24}, {1, 52}, {511, 24}, {1, 52}, {511, 24}, {1, 52}, {511, 24}, {1, 52}, {113, 24}};
static const shot_case case_t60 = {0, 508, 263, 34, 258, {0x277U, 0x133U, 0x266U, 0x351U, 0x444U, 0x577U, 0x632U, 0x705U, 0x110U, 0x223U, 0x376U, 0x431U, 0x564U, 0x617U, 0x702U, 0x175U}, 4, 192, runs_t60, 23, 0x185b9343U};
static const shot_run runs_tmed[] = {{23, 24}, {1, 52}, {511, 24}, {1, 52}, {511, 24}, {1, 52}, {511, 24}, {1, 52}, {511, 24}, {1, 52}, {511, 24}, {1, 52}, {511, 24}, {1, 52}, {511, 24}, {1, 52}, {511, 24}, {1, 52}, {511, 24}, {1, 52}, {511, 24}, {1, 52}, {511, 24}, {1, 52}, {511, 24}, {1, 52}, {494, 24}};
static const shot_case case_tmed = {1, 512, 313, 63, 276, {0x747U, 0x133U, 0x266U, 0x351U, 0x444U, 0x577U, 0x632U, 0x705U, 0x110U, 0x223U, 0x376U, 0x431U, 0x564U, 0x617U, 0x702U, 0x175U}, 0, 488, runs_tmed, 27, 0xea2b9864U};

static uint8_t screen[32000];

static void make_screen(void)
{
    uint32_t d0 = 0x13579BDFu, d1 = 0x2468ACE1u;
    for (unsigned i = 0; i < 8000; i++) {
        screen[4 * i] = (uint8_t)(d0 >> 24);
        screen[4 * i + 1] = (uint8_t)(d0 >> 16);
        screen[4 * i + 2] = (uint8_t)(d0 >> 8);
        screen[4 * i + 3] = (uint8_t)d0;
        d0 += d1;
        d0 = d0 << 1 | d0 >> 31;
    }
}

static uint16_t table(unsigned n)
{
    n &= 511u;
    return (uint16_t)((n & 7u) | ((n >> 3) & 7u) << 4 | ((n >> 6) & 7u) << 8);
}

static void render_case(const shot_case *c, uint32_t *out_crc)
{
    *out_crc = 0;
    rl_shifter s;
    CHECK(rl_shifter_init(&s, false, false));
    make_screen();
    memcpy(s.pal, c->pal, sizeof s.pal);
    unsigned de_start = c->line == 512u ? 60u : 56u;
    uint64_t t = c->start;
    unsigned k = c->index;
    unsigned run = 0, done = 0;
    bool more = true;
    rl_shifter_line l = {0};
    for (unsigned line = 0; line < c->lines; line++) {
        uint64_t start = (uint64_t)line * c->line;
        uint64_t end = start + c->line;
        while (more && t < end) {
            rl_shifter_palette(&s, t, 0, table(k++));
            if (run == c->nruns) {
                more = false;
                break;
            }
            t += c->runs[run].delta;
            if (++done == c->runs[run].n) {
                done = 0;
                run++;
            }
        }
        l.frame_start = line == 0;
        l.row = (int)line - ((int)c->first - (int)RL_SHIFTER_TOP);
        l.w = start + de_start - RL_SHIFTER_LEAD;
        l.end = end;
        l.mode = c->mode;
        l.data = line >= c->first && line < c->first + 200u ? screen + (line - c->first) * 160u : NULL;
        rl_shifter_render(&s, &l);
    }
    l.frame_start = true;
    l.row = -1;
    l.data = NULL;
    rl_shifter_render(&s, &l);
    unsigned w, h;
    const uint16_t *fb = rl_shifter_frame(&s, &w, &h);
    CHECK(fb != NULL);
    CHECK_EQ(w, RL_SHIFTER_COLOR_W);
    CHECK_EQ(h, RL_SHIFTER_COLOR_H);
    uint8_t row[RL_SHIFTER_COLOR_W * 2];
    uint32_t crc = 0;
    for (unsigned y = 0; y < c->rows; y++) {
        for (unsigned x = 0; x < w; x++) {
            row[2 * x] = (uint8_t)fb[y * w + x];
            row[2 * x + 1] = (uint8_t)(fb[y * w + x] >> 8);
        }
        crc = rl_crc32(crc, row, sizeof row);
    }
    rl_shifter_free(&s);
    *out_crc = crc;
}

TEST(low_50hz_frame_matches_hatari)
{
    uint32_t crc;
    render_case(&case_t50, &crc);
    CHECK_EQ(crc, case_t50.crc);
}

TEST(low_60hz_frame_matches_hatari)
{
    uint32_t crc;
    render_case(&case_t60, &crc);
    CHECK_EQ(crc, case_t60.crc);
}

TEST(medium_50hz_frame_matches_hatari)
{
    uint32_t crc;
    render_case(&case_tmed, &crc);
    CHECK_EQ(crc, case_tmed.crc);
}

TEST(levels_and_rgb)
{
    CHECK_EQ(rl_shifter_level(0x0777u), 0x0EEEu);
    CHECK_EQ(rl_shifter_level(0x0FFFu), 0x0FFFu);
    CHECK_EQ(rl_shifter_level(0x0008u), 0x0001u);
    CHECK_EQ(rl_shifter_rgb(0x0F80u), 0xFF8800u);
}

TEST(mono_pixels_follow_colour0_bit0)
{
    rl_shifter s;
    CHECK(rl_shifter_init(&s, true, false));
    uint8_t data[80];
    memset(data, 0, sizeof data);
    data[0] = 0x80u;
    rl_shifter_line l = {.row = 0, .frame_start = true, .w = 100, .end = 324, .data = data, .mode = 2};
    rl_shifter_render(&s, &l);
    rl_shifter_palette(&s, 330, 0, 1);
    l.frame_start = false;
    l.row = 1;
    l.w = 324;
    l.end = 548;
    rl_shifter_render(&s, &l);
    l.frame_start = true;
    l.row = -1;
    rl_shifter_render(&s, &l);
    unsigned w, h;
    const uint16_t *fb = rl_shifter_frame(&s, &w, &h);
    CHECK_EQ(w, RL_SHIFTER_MONO_W);
    CHECK_EQ(h, RL_SHIFTER_MONO_H);
    CHECK_EQ(fb[0], 0x0FFFu);
    CHECK_EQ(fb[1], 0u);
    CHECK_EQ(fb[w + 0], 0x0FFFu);
    CHECK_EQ(fb[w + 23], 0u);
    CHECK_EQ(fb[w + 24], 0x0FFFu);
    CHECK_EQ(fb[w + 25], 0x0FFFu);
    rl_shifter_free(&s);
}

TEST(writes_after_line_end_wait_and_state_round_trips)
{
    rl_shifter s, t;
    CHECK(rl_shifter_init(&s, false, true));
    CHECK(rl_shifter_init(&t, false, true));
    rl_shifter_palette(&s, 100, 3, 0x0F0Fu);
    rl_shifter_palette(&s, 900, 0, 0x0123u);
    rl_shifter_line l = {.row = 0, .frame_start = true, .w = 0, .end = 512, .mode = 0};
    rl_shifter_render(&s, &l);
    CHECK_EQ(s.pal[3], 0x0F0Fu);
    CHECK_EQ(s.pal[0], 0u);
    CHECK_EQ(s.ev_n, 1u);
    uint8_t buf[256];
    size_t n = rl_shifter_save(&s, buf, sizeof buf);
    CHECK(n > 0);
    CHECK_EQ(rl_shifter_save(&s, buf, n - 1), 0u);
    CHECK_EQ(rl_shifter_load(&t, buf, n), n);
    CHECK_EQ(t.pal[3], 0x0F0Fu);
    CHECK_EQ(t.ev_n, 1u);
    CHECK_EQ(t.ev[0].cycle, 900u);
    CHECK_EQ(rl_shifter_load(&t, buf, 10), 0u);
    l.frame_start = false;
    l.row = 1;
    l.w = 512;
    l.end = 1024;
    rl_shifter_render(&t, &l);
    CHECK_EQ(t.pal[0], 0x0123u);
    rl_shifter_free(&s);
    rl_shifter_free(&t);
}

static void machine_case(const shot_case *c, uint64_t frame_start, unsigned sync, unsigned res, uint32_t *out_crc)
{
    *out_crc = 0;
    rl_st m;
    rl_st_config cfg = {.model = RL_ST_MODEL_ST, .ram_kib = 1024};
    CHECK(rl_st_init(&m, &cfg));
    make_screen();
    for (unsigned i = 0; i < sizeof screen; i++)
        *rl_st_ram_ptr(&m, 0x010000u + i) = screen[i];
    rl_st_write(&m, 0xFF820A, 1, true, rl_st_ns(&m, 52), sync);
    rl_st_write(&m, 0xFF8260, 1, true, rl_st_ns(&m, 68), res);
    rl_st_write(&m, 0xFF8201, 1, true, rl_st_ns(&m, 84), 0x01);
    rl_st_write(&m, 0xFF8203, 1, true, rl_st_ns(&m, 100), 0x00);
    for (unsigned i = 0; i < 16; i++)
        rl_st_write(&m, 0xFF8240 + 2 * i, 2, true, rl_st_ns(&m, 120 + 20 * i), c->pal[i]);
    uint64_t t = frame_start + c->start;
    unsigned k = c->index;
    for (unsigned run = 0; run < c->nruns; run++) {
        for (unsigned j = 0; j < c->runs[run].n; j++) {
            rl_st_write(&m, 0xFF8240, 2, true, rl_st_ns(&m, t), table(k++));
            t += c->runs[run].delta;
        }
    }
    rl_st_write(&m, 0xFF8240, 2, true, rl_st_ns(&m, t), table(k));
    rl_st_run(&m, rl_st_ns(&m, frame_start + (uint64_t)c->line * c->lines + c->line + 1));
    unsigned w, h;
    const uint16_t *fb = rl_st_frame(&m, &w, &h);
    CHECK(fb != NULL);
    CHECK_EQ(w, RL_SHIFTER_COLOR_W);
    uint8_t row[RL_SHIFTER_COLOR_W * 2];
    uint32_t crc = 0;
    for (unsigned y = 0; y < c->rows; y++) {
        for (unsigned x = 0; x < w; x++) {
            row[2 * x] = (uint8_t)fb[y * w + x];
            row[2 * x + 1] = (uint8_t)(fb[y * w + x] >> 8);
        }
        crc = rl_crc32(crc, row, sizeof row);
    }
    rl_st_free(&m);
    *out_crc = crc;
}

TEST(machine_low_50hz_frame_matches_hatari)
{
    uint32_t crc;
    machine_case(&case_t50, 615420, 2, 0, &crc);
    CHECK_EQ(crc, case_t50.crc);
}

TEST(machine_low_60hz_frame_matches_hatari)
{
    uint32_t crc;
    machine_case(&case_t60, 534416, 0, 0, &crc);
    CHECK_EQ(crc, case_t60.crc);
}

TEST(machine_medium_50hz_frame_matches_hatari)
{
    uint32_t crc;
    machine_case(&case_tmed, 615420, 2, 1, &crc);
    CHECK_EQ(crc, case_tmed.crc);
}
