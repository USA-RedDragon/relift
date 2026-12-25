/**
 * @file vic2_test.c
 * @brief The VIC-II: frame length per model, the raster interrupt cycle, bad
 * line BA and AEC, sprite DMA stealing, the register file, the border unit,
 * pixel-exact text, bitmap and multicolor output from synthetic memory,
 * sprite pixels, collisions with their interrupt, the light pen, next_event
 * bounds and a long run against cycle stepping. Geometry and timing come
 * from Christian Bauer's article on the 6567/6569 (facts only): 63 x 312,
 * 65 x 263 and 64 x 262 cycles per frame, BA low three cycles ahead of AEC,
 * the display window at X 24 to 343 (31 to 334 with 38 columns) and raster
 * lines 51 to 250 (55 to 246 with 24 rows), sprites shown from the line after
 * their Y. The cycle at which the raster interrupt is raised (cycle 2 of its
 * line) and the output of the invalid modes are MAME's.
 *
 * Cycle numbers count from 1; the chip starts on line 0 at cycle 14 of the
 * line, as MAME's reset does, so line N cycle c (N >= 1) is cycle
 * cpl - 13 + cpl * (N - 1) + c.
 */
#include "runner.h"
#include "vic2.h"

#include <string.h>

#define MAX_LOG 20000
#define FB_BYTES (RL_VIC2_FB_WIDTH * RL_VIC2_FB_HEIGHT_PAL)
#define SENTINEL 0xee

#define R_CR1 0x11
#define R_RASTER 0x12
#define R_CR2 0x16
#define R_MEM 0x18
#define R_IRQ 0x19
#define R_IRQEN 0x1a
#define R_MSE 0x15
#define R_MM 0x1e
#define R_MD 0x1f
#define R_EC 0x20
#define R_B0C 0x21

typedef struct {
    char kind;
    uint64_t cycle;
    int value;
} event;

typedef struct {
    rl_vic2 v;
    uint8_t ram[0x4000];
    uint8_t cram[0x400];
    uint8_t fb[FB_BYTES];
    event log[MAX_LOG];
    unsigned count;
    rl_vic2_model model;
} rig;

static rig RIG[2];

static void record(rig *r, char kind, uint64_t cycle, int value)
{
    if (r->count < MAX_LOG) {
        r->log[r->count].kind = kind;
        r->log[r->count].cycle = cycle;
        r->log[r->count].value = value;
        r->count++;
    }
}

static uint8_t on_read(void *u, uint16_t addr)
{
    return ((rig *)u)->ram[addr & 0x3fff];
}

static uint8_t on_color(void *u, uint16_t off)
{
    return ((rig *)u)->cram[off & 0x3ff];
}

static void on_irq(void *u, uint64_t c, bool v)
{
    record(u, 'i', c, v);
}

static void on_ba(void *u, uint64_t c, bool v)
{
    record(u, 'b', c, v);
}

static void on_aec(void *u, uint64_t c, bool v)
{
    record(u, 'a', c, v);
}

static void on_frame(void *u, uint64_t c)
{
    record(u, 'f', c, 0);
}

static void rig_init(rig *r, rl_vic2_model model)
{
    memset(r, 0, sizeof *r);
    memset(r->fb, SENTINEL, sizeof r->fb);
    r->model = model;
    rl_vic2_pins pins = {
        .user = r,
        .read = on_read,
        .color = on_color,
        .irq = on_irq,
        .ba = on_ba,
        .aec = on_aec,
        .frame = on_frame,
    };
    rl_vic2_init(&r->v, model, &pins, r->fb, 0);
}

static uint64_t cpl(const rig *r)
{
    return rl_vic2_cycles_per_line(r->model);
}

static uint64_t at(const rig *r, unsigned line, unsigned c)
{
    return cpl(r) - 13 + cpl(r) * (line - 1) + c;
}

static uint64_t frame_cycles(const rig *r)
{
    return cpl(r) * rl_vic2_lines(r->model);
}

static void wr(rig *r, unsigned reg, uint8_t val)
{
    rl_vic2_write(&r->v, reg, val);
}

static uint8_t rd(rig *r, unsigned reg)
{
    return rl_vic2_read(&r->v, reg);
}

static void run_to(rig *r, uint64_t cycle)
{
    rl_vic2_run(&r->v, cycle);
}

static void run_before(rig *r, unsigned line, unsigned c)
{
    run_to(r, at(r, line, c) - 1);
}

static unsigned events_of(const rig *r, char kind, int value, uint64_t from, uint64_t to)
{
    unsigned n = 0;
    for (unsigned i = 0; i < r->count; i++)
        if (r->log[i].kind == kind && (value < 0 || r->log[i].value == value) && r->log[i].cycle >= from && r->log[i].cycle < to)
            n++;
    return n;
}

static const event *find_event(const rig *r, char kind, int value, uint64_t from)
{
    for (unsigned i = 0; i < r->count; i++)
        if (r->log[i].kind == kind && r->log[i].value == value && r->log[i].cycle >= from)
            return &r->log[i];
    return NULL;
}

static void text_setup(rig *r)
{
    wr(r, R_EC, 14);
    wr(r, R_B0C, 6);
    wr(r, R_MEM, 0x14);
    wr(r, R_CR1, 0x1b);
    wr(r, R_CR2, 0x08);
}

static void pal_rows_done(rig *r)
{
    run_to(r, at(r, 262, 5));
}

static uint8_t px(const rig *r, unsigned line, unsigned col)
{
    return r->fb[(line - 16) * RL_VIC2_FB_WIDTH + col];
}

static void fill_char(rig *r, unsigned code, const uint8_t rows[8])
{
    memcpy(&r->ram[0x1000 + code * 8], rows, 8);
}

TEST(vic2_frame_length_per_model)
{
    static const rl_vic2_model models[6] = {RL_VIC2_6569, RL_VIC2_8565, RL_VIC2_6567, RL_VIC2_8562, RL_VIC2_6567R56A, RL_VIC2_6566};
    static const uint64_t expect[6] = {19656, 19656, 17095, 17095, 16768, 16768};
    for (int m = 0; m < 6; m++) {
        rig *r = &RIG[0];
        rig_init(r, models[m]);
        run_to(r, 4 * expect[m] + 100);
        unsigned frames = 0;
        uint64_t prev = 0;
        for (unsigned i = 0; i < r->count; i++) {
            if (r->log[i].kind != 'f')
                continue;
            if (frames)
                CHECK_EQ(r->log[i].cycle - prev, expect[m]);
            prev = r->log[i].cycle;
            frames++;
        }
        CHECK(frames >= 3);
        CHECK_EQ(frame_cycles(r), expect[m]);
    }
}

TEST(vic2_line_and_cycle_counters_wrap_per_model)
{
    static const rl_vic2_model models[3] = {RL_VIC2_6569, RL_VIC2_6567, RL_VIC2_6567R56A};
    static const unsigned cycles[3] = {63, 65, 64};
    static const unsigned lines[3] = {312, 263, 262};
    for (int m = 0; m < 3; m++) {
        rig *r = &RIG[0];
        rig_init(r, models[m]);
        CHECK_EQ(rl_vic2_cycles_per_line(models[m]), cycles[m]);
        CHECK_EQ(rl_vic2_lines(models[m]), lines[m]);
        CHECK_EQ(rl_vic2_line_cycle(&r->v), 14);
        run_to(r, cycles[m] - 13);
        CHECK_EQ(rl_vic2_line_cycle(&r->v), 1);
        run_to(r, cycles[m] - 13 + 2);
        CHECK_EQ(rl_vic2_raster(&r->v), 1);
        CHECK_EQ(rl_vic2_line_cycle(&r->v), 3);
        run_to(r, (uint64_t)cycles[m] * lines[m] - 13 + 2);
        CHECK_EQ(rl_vic2_raster(&r->v), 0);
    }
}

TEST(vic2_raster_irq_comes_at_cycle_two_of_its_line)
{
    static const rl_vic2_model models[3] = {RL_VIC2_6569, RL_VIC2_6567, RL_VIC2_6567R56A};
    static const unsigned lines[3] = {100, 200, 255};
    for (int m = 0; m < 3; m++) {
        rig *r = &RIG[0];
        rig_init(r, models[m]);
        wr(r, R_RASTER, (uint8_t)lines[m]);
        wr(r, R_IRQEN, 1);
        run_to(r, at(r, lines[m], 20));
        const event *e = find_event(r, 'i', 1, 0);
        CHECK(e != NULL);
        CHECK_EQ(e->cycle, at(r, lines[m], 2));
        CHECK_EQ(events_of(r, 'i', -1, 0, UINT64_MAX), 1);
        CHECK_EQ(rd(r, R_IRQ), 0xf1);
        wr(r, R_IRQ, 1);
        CHECK_EQ(rd(r, R_IRQ), 0x70);
        CHECK(find_event(r, 'i', 0, 0) != NULL);
        CHECK(!rl_vic2_irq_r(&r->v));
        run_to(r, at(r, lines[m] + 1, 20));
        CHECK_EQ(events_of(r, 'i', -1, 0, UINT64_MAX), 2);
    }
}

TEST(vic2_raster_irq_on_the_ninth_bit_line)
{
    rig *r = &RIG[0];
    rig_init(r, RL_VIC2_6569);
    wr(r, R_RASTER, 0x2c);
    wr(r, R_CR1, 0x9b);
    wr(r, R_IRQEN, 1);
    run_to(r, at(r, 300, 20));
    const event *e = find_event(r, 'i', 1, 0);
    CHECK(e != NULL);
    CHECK_EQ(e->cycle, at(r, 300, 2));
    CHECK_EQ(rd(r, R_CR1) & 0x80, 0x80);
    CHECK_EQ(rd(r, R_RASTER), 300 & 0xff);
}

TEST(vic2_raster_irq_masked_sets_the_flag_only)
{
    rig *r = &RIG[0];
    rig_init(r, RL_VIC2_6569);
    wr(r, R_RASTER, 80);
    run_to(r, at(r, 80, 20));
    CHECK_EQ(events_of(r, 'i', -1, 0, UINT64_MAX), 0);
    CHECK_EQ(rd(r, R_IRQ), 0x71);
    wr(r, R_IRQEN, 1);
    CHECK(rl_vic2_irq_r(&r->v));
    CHECK_EQ(rd(r, R_IRQ), 0xf1);
}

TEST(vic2_bad_line_ba_leads_aec_by_three_and_steals_forty)
{
    rig *r = &RIG[0];
    rig_init(r, RL_VIC2_6569);
    wr(r, R_CR1, 0x1b);
    unsigned ba_low = 0;
    unsigned aec_low = 0;
    run_before(r, 51, 1);
    for (unsigned c = 1; c <= 63; c++) {
        run_to(r, at(r, 51, c));
        if (!rl_vic2_ba_r(&r->v))
            ba_low++;
        if (!rl_vic2_aec_r(&r->v))
            aec_low++;
    }
    CHECK_EQ(ba_low, 43);
    CHECK_EQ(aec_low, 40);
    const event *ba_fall = find_event(r, 'b', 0, at(r, 51, 1));
    const event *aec_fall = find_event(r, 'a', 0, at(r, 51, 1));
    const event *ba_rise = find_event(r, 'b', 1, at(r, 51, 1));
    const event *aec_rise = find_event(r, 'a', 1, at(r, 51, 1));
    CHECK(ba_fall && aec_fall && ba_rise && aec_rise);
    CHECK_EQ(ba_fall->cycle, at(r, 51, 12));
    CHECK_EQ(aec_fall->cycle, at(r, 51, 15));
    CHECK_EQ(ba_rise->cycle, at(r, 51, 55));
    CHECK_EQ(aec_rise->cycle, at(r, 51, 55));
}

TEST(vic2_no_bad_line_when_den_is_off_or_line_does_not_match)
{
    rig *r = &RIG[0];
    rig_init(r, RL_VIC2_6569);
    wr(r, R_CR1, 0x0b);
    run_to(r, at(r, 80, 63));
    CHECK_EQ(events_of(r, 'b', 0, 0, UINT64_MAX), 0);

    rig *s = &RIG[1];
    rig_init(s, RL_VIC2_6569);
    wr(s, R_CR1, 0x1b);
    run_to(s, at(s, 60, 63));
    CHECK_EQ(events_of(s, 'b', 0, 0, UINT64_MAX), 2);
    CHECK_EQ(events_of(s, 'b', 0, at(s, 52, 1), at(s, 59, 1)), 0);
    CHECK_EQ(events_of(s, 'b', 0, at(s, 59, 1), at(s, 60, 1)), 1);
}

static void badline_rig(rig *r)
{
    rig_init(r, RL_VIC2_6569);
    wr(r, R_CR1, 0x1b);
}

TEST(vic2_cpu_after_skips_the_bad_line_stall)
{
    rig *r = &RIG[0];
    badline_rig(r);
    uint64_t start = at(r, 51, 1) - 1;
    CHECK_EQ(rl_vic2_cpu_after(&r->v, start, 63), start + 63 + 43);
    badline_rig(r);
    CHECK_EQ(rl_vic2_cpu_after(&r->v, start, 11), start + 11);
    badline_rig(r);
    CHECK_EQ(rl_vic2_cpu_after(&r->v, start, 12), start + 12 + 43);
    badline_rig(r);
    uint64_t quiet = at(r, 52, 1) - 1;
    CHECK_EQ(rl_vic2_cpu_after(&r->v, quiet, 63), quiet + 63);
    CHECK_EQ(rl_vic2_cpu_after(&r->v, quiet, 0), quiet);
    badline_rig(r);
    CHECK_EQ(rl_vic2_cpu_wait(&r->v, at(r, 51, 12) - 1, false), at(r, 51, 55));
    badline_rig(r);
    CHECK_EQ(rl_vic2_cpu_wait(&r->v, at(r, 51, 12) - 1, true), at(r, 51, 12));
}

TEST(vic2_cpu_after_agrees_with_stepping_the_chip)
{
    static const rl_vic2_model models[3] = {RL_VIC2_6569, RL_VIC2_6567, RL_VIC2_6567R56A};
    for (int m = 0; m < 3; m++) {
        rig *a = &RIG[0];
        rig *b = &RIG[1];
        rig_init(a, models[m]);
        rig_init(b, models[m]);
        for (rig *r = a; r <= b; r++) {
            wr(r, R_CR1, 0x1b);
            wr(r, R_MSE, 0x81);
            wr(r, 1, 120);
            wr(r, 15, 123);
        }
        uint64_t start = at(a, 118, 30) - 1;
        run_to(b, start);
        uint64_t want = start;
        uint32_t n = 3 * (uint32_t)cpl(a);
        uint32_t done = 0;
        while (done < n) {
            want++;
            run_to(b, want);
            if (rl_vic2_ba_r(&b->v))
                done++;
        }
        CHECK_EQ(rl_vic2_cpu_after(&a->v, start, n), want);
    }
}

static void dma_rig(rig *r, unsigned count)
{
    rig_init(r, RL_VIC2_6569);
    wr(r, R_CR1, 0x0b);
    for (unsigned i = 0; i < count; i++)
        wr(r, 1 + 2 * i, 100);
    wr(r, R_MSE, (uint8_t)((1u << count) - 1));
}

static void count_steals(rig *r, unsigned *ba_low, unsigned *aec_low)
{
    *ba_low = 0;
    *aec_low = 0;
    for (unsigned i = 0; i < 63; i++) {
        run_to(r, at(r, 100, 20) + i);
        if (!rl_vic2_ba_r(&r->v))
            (*ba_low)++;
        if (!rl_vic2_aec_r(&r->v))
            (*aec_low)++;
    }
}

TEST(vic2_sprite_dma_for_sprite_zero_only)
{
    rig *r = &RIG[0];
    dma_rig(r, 1);
    run_to(r, at(r, 99, 55));
    CHECK_EQ(events_of(r, 'b', 0, 0, UINT64_MAX), 0);
    run_before(r, 100, 20);
    unsigned ba_low;
    unsigned aec_low;
    count_steals(r, &ba_low, &aec_low);
    CHECK_EQ(ba_low, 5);
    CHECK_EQ(aec_low, 2);
    const event *ba_fall = find_event(r, 'b', 0, 0);
    const event *aec_fall = find_event(r, 'a', 0, 0);
    CHECK(ba_fall && aec_fall);
    CHECK_EQ(ba_fall->cycle, at(r, 100, 55));
    CHECK_EQ(aec_fall->cycle, at(r, 100, 58));
    run_to(r, at(r, 140, 1));
    CHECK_EQ(events_of(r, 'b', 0, 0, UINT64_MAX), 21);
    CHECK_EQ(events_of(r, 'a', 0, 0, UINT64_MAX), 21);

    dma_rig(r, 1);
    uint64_t start = at(r, 100, 50) - 1;
    CHECK_EQ(rl_vic2_cpu_after(&r->v, start, 20), start + 25);
}

TEST(vic2_sprite_dma_for_all_eight_sprites)
{
    rig *r = &RIG[0];
    dma_rig(r, 8);
    run_before(r, 100, 20);
    unsigned ba_low;
    unsigned aec_low;
    count_steals(r, &ba_low, &aec_low);
    CHECK_EQ(ba_low, 19);
    CHECK_EQ(aec_low, 16);
    dma_rig(r, 8);
    uint64_t start = at(r, 100, 20) - 1;
    CHECK_EQ(rl_vic2_cpu_after(&r->v, start, 63), start + 63 + 19);
}

TEST(vic2_registers_read_back_with_unused_bits_set)
{
    static const uint8_t ones[0x40] = {
        [0x16] = 0xc0, [0x18] = 0x01, [0x19] = 0x70, [0x1a] = 0xf0,
        [0x20] = 0xf0, [0x21] = 0xf0, [0x22] = 0xf0, [0x23] = 0xf0, [0x24] = 0xf0, [0x25] = 0xf0, [0x26] = 0xf0,
        [0x27] = 0xf0, [0x28] = 0xf0, [0x29] = 0xf0, [0x2a] = 0xf0, [0x2b] = 0xf0, [0x2c] = 0xf0, [0x2d] = 0xf0,
        [0x2e] = 0xf0, [0x2f] = 0xff,
    };
    rig *r = &RIG[0];
    rig_init(r, RL_VIC2_6569);
    for (unsigned reg = 0x2f; reg < 0x40; reg++)
        CHECK_EQ(rd(r, reg), 0xff);
    for (unsigned reg = 0; reg < 0x2f; reg++) {
        if (reg == R_CR1 || reg == R_RASTER || reg == R_IRQ || reg == R_IRQEN || reg == 0x13 || reg == 0x14 || reg == R_MM || reg == R_MD)
            continue;
        wr(r, reg, 0x00);
        CHECK_EQ(rd(r, reg), ones[reg]);
        wr(r, reg, 0xff);
        CHECK_EQ(rd(r, reg), 0xff);
    }
    wr(r, R_IRQEN, 0x00);
    CHECK_EQ(rd(r, R_IRQEN), 0xf0);
    wr(r, R_IRQEN, 0xff);
    CHECK_EQ(rd(r, R_IRQEN), 0xff);
    CHECK_EQ(rd(r, R_IRQ), 0x70);
    CHECK_EQ(rd(r, 0x13), 0x00);
    CHECK_EQ(rd(r, 0x14), 0x00);
    CHECK_EQ(rd(r, 0x40 + 0x20), 0xff);
    CHECK_EQ(rl_vic2_peek(&r->v, 0x16), 0xff);
}

TEST(vic2_raster_registers_split_the_ninth_bit)
{
    rig *r = &RIG[0];
    rig_init(r, RL_VIC2_6569);
    wr(r, R_CR1, 0x1b);
    run_to(r, at(r, 270, 30));
    CHECK_EQ(rd(r, R_RASTER), 270 & 0xff);
    CHECK_EQ(rd(r, R_CR1), 0x1b | 0x80);
    run_to(r, at(r, 100, 30) + frame_cycles(r));
    CHECK_EQ(rd(r, R_RASTER), 100);
    CHECK_EQ(rd(r, R_CR1), 0x1b);
}

static void check_row(const rig *r, unsigned line, unsigned col0, const uint8_t *want, unsigned n)
{
    for (unsigned i = 0; i < n; i++)
        if (px(r, line, col0 + i) != want[i])
            t_fail(__FILE__, __LINE__, "pixel", px(r, line, col0 + i), want[i], 1);
}

TEST(vic2_forty_column_border_is_x24_to_x343)
{
    rig *r = &RIG[0];
    rig_init(r, RL_VIC2_6569);
    text_setup(r);
    pal_rows_done(r);
    for (unsigned line = 60; line < 200; line += 37) {
        for (unsigned col = 0; col < 32; col++)
            CHECK_EQ(px(r, line, col), 14);
        for (unsigned col = 32; col < 352; col++)
            CHECK_EQ(px(r, line, col), 6);
        for (unsigned col = 352; col < 384; col++)
            CHECK_EQ(px(r, line, col), 14);
    }
}

TEST(vic2_thirty_eight_column_border_is_x31_to_x334)
{
    rig *r = &RIG[0];
    rig_init(r, RL_VIC2_6569);
    text_setup(r);
    wr(r, R_CR2, 0x00);
    pal_rows_done(r);
    for (unsigned line = 60; line < 200; line += 37) {
        for (unsigned col = 0; col < 39; col++)
            CHECK_EQ(px(r, line, col), 14);
        for (unsigned col = 39; col < 343; col++)
            CHECK_EQ(px(r, line, col), 6);
        for (unsigned col = 343; col < 384; col++)
            CHECK_EQ(px(r, line, col), 14);
    }
}

TEST(vic2_row_border_is_line_51_to_250_and_55_to_246_with_24_rows)
{
    rig *r = &RIG[0];
    rig_init(r, RL_VIC2_6569);
    text_setup(r);
    pal_rows_done(r);
    CHECK_EQ(px(r, 50, 100), 14);
    CHECK_EQ(px(r, 51, 100), 6);
    CHECK_EQ(px(r, 250, 100), 6);
    CHECK_EQ(px(r, 251, 100), 14);

    rig *s = &RIG[1];
    rig_init(s, RL_VIC2_6569);
    text_setup(s);
    wr(s, R_CR1, 0x13);
    pal_rows_done(s);
    CHECK_EQ(px(s, 54, 100), 14);
    CHECK_EQ(px(s, 55, 100), 6);
    CHECK_EQ(px(s, 246, 100), 6);
    CHECK_EQ(px(s, 247, 100), 14);
}

TEST(vic2_blank_frame_shows_the_border_color_only)
{
    static const rl_vic2_model models[3] = {RL_VIC2_6569, RL_VIC2_6567, RL_VIC2_8565};
    for (int m = 0; m < 3; m++) {
        rig *r = &RIG[0];
        rig_init(r, models[m]);
        wr(r, R_EC, 2);
        wr(r, R_B0C, 6);
        wr(r, R_CR1, 0x0b);
        run_to(r, 2 * frame_cycles(r));
        unsigned h = rl_vic2_fb_height(models[m]);
        for (unsigned i = 0; i < h * RL_VIC2_FB_WIDTH; i++)
            CHECK_EQ(r->fb[i], 2);
        if (h < RL_VIC2_FB_HEIGHT_PAL)
            CHECK_EQ(r->fb[h * RL_VIC2_FB_WIDTH], SENTINEL);
    }
}

TEST(vic2_text_line_matches_the_synthetic_charset_pixel_for_pixel)
{
    rig *r = &RIG[0];
    rig_init(r, RL_VIC2_6569);
    text_setup(r);
    uint8_t shapes[4][8] = {
        {0x3c, 0x42, 0x81, 0x81, 0xff, 0x81, 0x81, 0x00},
        {0xaa, 0x55, 0xaa, 0x55, 0xf0, 0x0f, 0xf0, 0x0f},
        {0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80},
        {0xff, 0x00, 0xff, 0x00, 0xc3, 0x3c, 0xc3, 0x3c},
    };
    for (unsigned c = 0; c < 4; c++)
        fill_char(r, 1 + c, shapes[c]);
    for (unsigned k = 0; k < 8; k++) {
        r->ram[0x400 + 40 * 2 + 3 + k] = (uint8_t)(1 + (k % 4));
        r->cram[40 * 2 + 3 + k] = (uint8_t)(1 + k);
    }
    pal_rows_done(r);
    for (unsigned rc = 0; rc < 8; rc++) {
        uint8_t want[64];
        for (unsigned k = 0; k < 8; k++)
            for (unsigned b = 0; b < 8; b++)
                want[k * 8 + b] = (shapes[k % 4][rc] >> (7 - b)) & 1 ? (uint8_t)(1 + k) : 6;
        check_row(r, 51 + 16 + rc, 32 + 3 * 8, want, 64);
    }
    uint8_t blank[24];
    memset(blank, 6, sizeof blank);
    check_row(r, 51 + 16, 32, blank, 24);
    check_row(r, 51 + 16, 32 + 11 * 8, blank, 24);
}

TEST(vic2_text_x_scroll_moves_the_row_right)
{
    rig *r = &RIG[0];
    rig_init(r, RL_VIC2_6569);
    text_setup(r);
    wr(r, R_CR2, 0x08 | 3);
    static const uint8_t solid[8] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
    fill_char(r, 1, solid);
    r->ram[0x400 + 40 * 5 + 10] = 1;
    r->cram[40 * 5 + 10] = 3;
    pal_rows_done(r);
    unsigned line = 51 + 40;
    CHECK_EQ(px(r, line, 32 + 80 + 2), 6);
    CHECK_EQ(px(r, line, 32 + 80 + 3), 3);
    CHECK_EQ(px(r, line, 32 + 80 + 10), 3);
    CHECK_EQ(px(r, line, 32 + 80 + 11), 6);
}

TEST(vic2_ecm_text_selects_the_background_by_the_top_code_bits)
{
    rig *r = &RIG[0];
    rig_init(r, RL_VIC2_6569);
    text_setup(r);
    run_to(r, 10);
    wr(r, R_CR1, 0x5b);
    wr(r, 0x22, 7);
    wr(r, 0x23, 8);
    wr(r, 0x24, 9);
    static const uint8_t shape[8] = {0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80};
    fill_char(r, 1, shape);
    for (unsigned k = 0; k < 4; k++) {
        r->ram[0x400 + k] = (uint8_t)(1 | (k << 6));
        r->cram[k] = 5;
    }
    pal_rows_done(r);
    unsigned line = 51 + 2;
    static const uint8_t bg[4] = {6, 7, 8, 9};
    for (unsigned k = 0; k < 4; k++) {
        CHECK_EQ(px(r, line, 32 + 8 * k), 5);
        for (unsigned b = 1; b < 8; b++)
            CHECK_EQ(px(r, line, 32 + 8 * k + b), bg[k]);
    }
}

TEST(vic2_standard_bitmap_uses_the_two_screen_nibbles)
{
    rig *r = &RIG[0];
    rig_init(r, RL_VIC2_6569);
    wr(r, R_EC, 14);
    wr(r, R_B0C, 6);
    wr(r, R_MEM, 0x18);
    wr(r, R_CR1, 0x3b);
    wr(r, R_CR2, 0x08);
    for (unsigned rc = 0; rc < 8; rc++)
        r->ram[0x2000 + rc] = (uint8_t)(0xa5 ^ (rc * 0x11));
    r->ram[0x400] = 0x3d;
    r->cram[0] = 1;
    pal_rows_done(r);
    for (unsigned rc = 0; rc < 8; rc++)
        for (unsigned b = 0; b < 8; b++) {
            uint8_t bits = (uint8_t)(0xa5 ^ (rc * 0x11));
            CHECK_EQ(px(r, 51 + rc, 32 + b), (bits >> (7 - b)) & 1 ? 3 : 13);
        }
}

TEST(vic2_multicolor_text_pairs_when_color_bit_three_is_set)
{
    rig *r = &RIG[0];
    rig_init(r, RL_VIC2_6569);
    text_setup(r);
    wr(r, R_CR2, 0x18);
    wr(r, 0x22, 7);
    wr(r, 0x23, 8);
    static const uint8_t shape[8] = {0x1b, 0xe4, 0x1b, 0xe4, 0x1b, 0xe4, 0x1b, 0xe4};
    fill_char(r, 1, shape);
    r->ram[0x400] = 1;
    r->cram[0] = 0x0b;
    r->ram[0x401] = 1;
    r->cram[1] = 0x03;
    pal_rows_done(r);
    static const uint8_t mc_even[8] = {6, 6, 7, 7, 8, 8, 3, 3};
    static const uint8_t mc_odd[8] = {3, 3, 8, 8, 7, 7, 6, 6};
    check_row(r, 51, 32, mc_even, 8);
    check_row(r, 51 + 1, 32, mc_odd, 8);
    static const uint8_t hires_even[8] = {6, 6, 6, 3, 3, 6, 3, 3};
    check_row(r, 51, 40, hires_even, 8);
}

TEST(vic2_multicolor_bitmap_pixel_pairs)
{
    rig *r = &RIG[0];
    rig_init(r, RL_VIC2_6569);
    wr(r, R_EC, 14);
    wr(r, R_B0C, 6);
    wr(r, R_MEM, 0x18);
    wr(r, R_CR1, 0x3b);
    wr(r, R_CR2, 0x18);
    for (unsigned k = 0; k < 4; k++) {
        r->ram[0x2000 + 8 * k + 0] = 0x1b;
        r->ram[0x2000 + 8 * k + 1] = 0xe4;
        r->ram[0x2000 + 8 * k + 2] = 0x55;
        r->ram[0x2000 + 8 * k + 3] = 0xaa;
        r->ram[0x400 + k] = 0x5a;
        r->cram[k] = 0x0d;
    }
    pal_rows_done(r);
    static const uint8_t row0[8] = {6, 6, 5, 5, 10, 10, 13, 13};
    static const uint8_t row1[8] = {13, 13, 10, 10, 5, 5, 6, 6};
    static const uint8_t row2[8] = {5, 5, 5, 5, 5, 5, 5, 5};
    static const uint8_t row3[8] = {10, 10, 10, 10, 10, 10, 10, 10};
    for (unsigned k = 0; k < 4; k++) {
        check_row(r, 51, 32 + 8 * k, row0, 8);
        check_row(r, 51 + 1, 32 + 8 * k, row1, 8);
        check_row(r, 51 + 2, 32 + 8 * k, row2, 8);
        check_row(r, 51 + 3, 32 + 8 * k, row3, 8);
    }
}

TEST(vic2_invalid_modes_render_black)
{
    static const uint8_t cr1[2] = {0x7b, 0x7b};
    static const uint8_t cr2[2] = {0x08, 0x18};
    for (int m = 0; m < 2; m++) {
        rig *r = &RIG[0];
        rig_init(r, RL_VIC2_6569);
        wr(r, R_EC, 14);
        wr(r, R_B0C, 6);
        wr(r, R_MEM, 0x18);
        wr(r, R_CR1, cr1[m]);
        wr(r, R_CR2, cr2[m]);
        for (unsigned i = 0; i < 0x400; i++) {
            r->ram[0x400 + i] = 0x5a;
            r->cram[i] = 0x0d;
        }
        for (unsigned i = 0; i < 0x2000; i++)
            r->ram[0x2000 + i] = (uint8_t)(i * 7);
        pal_rows_done(r);
        for (unsigned line = 60; line < 200; line += 13)
            for (unsigned col = 32; col < 352; col++)
                CHECK_EQ(px(r, line, col), 0);
        CHECK_EQ(px(r, 60, 5), 14);
    }
}

static void sprite_setup(rig *r, unsigned count)
{
    wr(r, R_EC, 14);
    wr(r, R_B0C, 6);
    wr(r, R_MEM, 0x14);
    wr(r, R_RASTER, 250);
    wr(r, R_CR1, 0x1b);
    wr(r, R_CR2, 0x08);
    for (unsigned i = 0; i < 64; i++)
        r->ram[0x340 + i] = 0xff;
    for (unsigned i = 0; i < count; i++) {
        r->ram[0x7f8 + i] = 13;
        wr(r, 2 * i, (uint8_t)(100 + 40 * i));
        wr(r, 1 + 2 * i, 100);
        wr(r, 0x27 + i, (uint8_t)(1 + i));
    }
    wr(r, R_MSE, (uint8_t)((1u << count) - 1));
    wr(r, R_RASTER, 250);
}

TEST(vic2_sprite_pixels_start_the_line_after_y_at_x)
{
    rig *r = &RIG[0];
    rig_init(r, RL_VIC2_6569);
    sprite_setup(r, 1);
    pal_rows_done(r);
    for (unsigned line = 99; line <= 123; line++) {
        for (unsigned col = 100; col < 140; col++) {
            unsigned fbcol = (100 + 504 - 404) % 504 + (col - 100) - 92;
            uint8_t want = (line >= 101 && line <= 121 && col >= 100 && col < 124) ? 1 : 6;
            CHECK_EQ(px(r, line, fbcol), want);
        }
    }
}

TEST(vic2_sprite_sprite_collision_sets_the_register_and_irq)
{
    rig *r = &RIG[0];
    rig_init(r, RL_VIC2_6569);
    sprite_setup(r, 2);
    wr(r, 0, 100);
    wr(r, 2, 110);
    wr(r, R_IRQEN, 0x04);
    run_to(r, at(r, 130, 10));
    CHECK_EQ(events_of(r, 'i', 1, 0, UINT64_MAX), 1);
    const event *e = find_event(r, 'i', 1, 0);
    CHECK(e->cycle >= at(r, 101, 1));
    CHECK(e->cycle < at(r, 102, 1));
    CHECK_EQ(rd(r, R_IRQ), 0xf4);
    CHECK(rl_vic2_irq_r(&r->v));
    CHECK_EQ(rd(r, R_MM), 0x03);
    CHECK_EQ(rd(r, R_MD), 0x00);
    CHECK_EQ(rd(r, R_MM), 0x00);
    wr(r, R_IRQ, 0x04);
    CHECK_EQ(rd(r, R_IRQ), 0x70);
    CHECK(!rl_vic2_irq_r(&r->v));
}

TEST(vic2_sprite_background_collision_sets_the_register_and_irq)
{
    rig *r = &RIG[0];
    rig_init(r, RL_VIC2_6569);
    sprite_setup(r, 1);
    static const uint8_t solid[8] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
    fill_char(r, 1, solid);
    for (unsigned i = 0; i < 40; i++)
        r->ram[0x400 + 40 * 6 + i] = 1;
    wr(r, R_IRQEN, 0x02);
    run_to(r, at(r, 140, 10));
    CHECK_EQ(events_of(r, 'i', 1, 0, UINT64_MAX), 1);
    CHECK_EQ(rd(r, R_IRQ), 0xf2);
    CHECK_EQ(rd(r, R_MD), 0x01);
    CHECK_EQ(rd(r, R_MD), 0x00);
    CHECK_EQ(rd(r, R_MM), 0x00);
}

TEST(vic2_apart_or_over_blank_sprites_do_not_collide)
{
    rig *r = &RIG[0];
    rig_init(r, RL_VIC2_6569);
    sprite_setup(r, 3);
    wr(r, R_IRQEN, 0x06);
    run_to(r, at(r, 200, 10));
    CHECK_EQ(rd(r, R_MM), 0x00);
    CHECK_EQ(rd(r, R_MD), 0x00);
    CHECK_EQ(events_of(r, 'i', 1, 0, UINT64_MAX), 0);
    CHECK_EQ(rd(r, R_IRQ), 0x70);
}

TEST(vic2_light_pen_latches_once_per_frame)
{
    rig *r = &RIG[0];
    rig_init(r, RL_VIC2_6569);
    wr(r, R_RASTER, 250);
    wr(r, R_IRQEN, 0x08);
    run_to(r, at(r, 100, 20));
    rl_vic2_lp_w(&r->v, false);
    run_to(r, at(r, 100, 25));
    CHECK_EQ(rd(r, 0x14), 100);
    CHECK_EQ(rd(r, R_IRQ), 0xf8);
    unsigned lpx = rd(r, 0x13);
    CHECK(lpx != 0);
    rl_vic2_lp_w(&r->v, true);
    wr(r, R_IRQ, 0x08);
    rl_vic2_lp_w(&r->v, false);
    run_to(r, at(r, 150, 25));
    CHECK_EQ(rd(r, 0x14), 100);
    CHECK_EQ(rd(r, 0x13), lpx);
    CHECK_EQ(rd(r, R_IRQ), 0x70);
    rl_vic2_lp_w(&r->v, true);
    run_to(r, at(r, 20, 25) + frame_cycles(r));
    rl_vic2_lp_w(&r->v, false);
    run_to(r, at(r, 20, 30) + frame_cycles(r));
    CHECK_EQ(rd(r, 0x14), 20);
}

static void busy_setup(rig *r)
{
    sprite_setup(r, 3);
    static const uint8_t shape[8] = {0xaa, 0x55, 0xff, 0x00, 0xc3, 0x3c, 0xf0, 0x0f};
    fill_char(r, 1, shape);
    fill_char(r, 2, shape);
    for (unsigned i = 0; i < 1000; i++) {
        r->ram[0x400 + i] = (uint8_t)(1 + (i % 2));
        r->cram[i] = (uint8_t)(i % 15);
    }
    wr(r, R_RASTER, 130);
    wr(r, R_IRQEN, 0x01);
    wr(r, 2, 102);
}

TEST(vic2_next_event_is_never_after_the_next_irq_ba_aec_or_frame_event)
{
    static const rl_vic2_model models[2] = {RL_VIC2_6569, RL_VIC2_6567};
    for (int m = 0; m < 2; m++) {
        rig *a = &RIG[0];
        rig *b = &RIG[1];
        rig_init(a, models[m]);
        rig_init(b, models[m]);
        busy_setup(a);
        busy_setup(b);
        uint64_t end = 2 * frame_cycles(a) + 500;
        run_to(b, end);
        unsigned seen = 0;
        while (rl_vic2_cycle(&a->v) < end - 200) {
            uint64_t now = rl_vic2_cycle(&a->v);
            uint64_t next = rl_vic2_next_event(&a->v);
            CHECK(next > now);
            uint64_t first = UINT64_MAX;
            for (unsigned i = 0; i < b->count; i++)
                if (b->log[i].cycle > now && b->log[i].cycle < first)
                    first = b->log[i].cycle;
            CHECK(next <= first);
            unsigned before = a->count;
            run_to(a, next - 1);
            CHECK_EQ(a->count, before);
            run_to(a, next);
            if (a->count != before)
                seen++;
        }
        CHECK(seen > 50);
        CHECK(find_event(a, 'i', 1, 0) != NULL);
        CHECK(find_event(a, 'f', 0, 0) != NULL);
    }
}

TEST(vic2_next_event_without_interrupts_stops_at_ba_or_frame_end)
{
    rig *r = &RIG[0];
    rig_init(r, RL_VIC2_6569);
    wr(r, R_CR1, 0x0b);
    run_to(r, at(r, 10, 1));
    uint64_t next = rl_vic2_next_event(&r->v);
    CHECK(next > rl_vic2_cycle(&r->v));
    CHECK(next <= at(r, 288, 1));
    run_to(r, next - 1);
    unsigned before = r->count;
    run_to(r, next);
    CHECK(r->count >= before);
}

TEST(vic2_long_run_matches_cycle_stepping)
{
    static const rl_vic2_model models[3] = {RL_VIC2_6569, RL_VIC2_6567, RL_VIC2_8562};
    for (int m = 0; m < 3; m++) {
        rig *a = &RIG[0];
        rig *b = &RIG[1];
        rig_init(a, models[m]);
        rig_init(b, models[m]);
        busy_setup(a);
        busy_setup(b);
        uint64_t end = 2 * frame_cycles(a) + 77;
        uint64_t write_at = at(a, 150, 30);
        uint64_t read_at = at(a, 120, 12);
        run_to(a, read_at);
        uint8_t ra = rd(a, R_MM);
        run_to(a, write_at);
        wr(a, R_EC, 2);
        wr(a, R_CR2, 0x18);
        run_to(a, end);
        uint8_t rb = 0;
        for (uint64_t c = 1; c <= end; c++) {
            run_to(b, c);
            if (c == read_at)
                rb = rd(b, R_MM);
            if (c == write_at) {
                wr(b, R_EC, 2);
                wr(b, R_CR2, 0x18);
            }
        }
        CHECK_EQ(ra, rb);
        CHECK_EQ(a->count, b->count);
        CHECK(memcmp(a->log, b->log, a->count * sizeof a->log[0]) == 0);
        CHECK(memcmp(a->fb, b->fb, sizeof a->fb) == 0);
        CHECK_EQ(rl_vic2_cycle(&a->v), rl_vic2_cycle(&b->v));
        for (unsigned reg = 0; reg < 0x2f; reg++)
            CHECK_EQ(rl_vic2_peek(&a->v, reg), rl_vic2_peek(&b->v, reg));
    }
}

TEST(vic2_palettes_are_mames)
{
    CHECK_EQ(rl_vic2_palette_pal[1], 0xffffff);
    CHECK_EQ(rl_vic2_palette_pal[2], 0x96282e);
    CHECK_EQ(rl_vic2_palette_ntsc[2], 0x7c352b);
    CHECK_EQ(rl_vic2_palette_ntsc_old[3], 0x87d3de);
    CHECK(rl_vic2_palette(RL_VIC2_6569) == rl_vic2_palette_pal);
    CHECK(rl_vic2_palette(RL_VIC2_8565) == rl_vic2_palette_pal);
    CHECK(rl_vic2_palette(RL_VIC2_6567) == rl_vic2_palette_ntsc);
    CHECK(rl_vic2_palette(RL_VIC2_6567R56A) == rl_vic2_palette_ntsc_old);
    CHECK_EQ(rl_vic2_fb_height(RL_VIC2_6569), 272);
    CHECK_EQ(rl_vic2_fb_height(RL_VIC2_6567), 247);
}

TEST(vic2_bus_is_the_last_byte_fetched_from_memory)
{
    rig *r = &RIG[0];
    rig_init(r, RL_VIC2_6569);
    CHECK_EQ(rl_vic2_bus(&r->v), 0);
    memset(r->ram, 0x5c, sizeof r->ram);
    rl_vic2_run(&r->v, 200);
    CHECK_EQ(rl_vic2_bus(&r->v), 0x5c);
    memset(r->ram, 0xa3, sizeof r->ram);
    rl_vic2_run(&r->v, 400);
    CHECK_EQ(rl_vic2_bus(&r->v), 0xa3);
    CHECK(rl_vic2_cpu_after(&r->v, 400, 100) >= 500);
    CHECK_EQ(rl_vic2_bus(&r->v), 0xa3);
}
