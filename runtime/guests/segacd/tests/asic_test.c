/**
 * @file asic_test.c
 * @brief The Sega CD stamp renderer: registers, identity and scaled traces,
 * stamp rotation and flips, repeat and edge clipping, priority modes, stamp 0
 * transparency, 32x32 stamps, the 16x16 screen map, the offset register, the
 * busy flag and interrupt timing, and Word RAM writes landing between dots
 * and between trace vector reads. Expectations come from a model in this
 * file that works in pixel coordinates (stamp grids, a logical image) rather
 * than in the renderer's nibble addresses.
 */
#include "asic.h"
#include "runner.h"

#include <string.h>

static uint16_t wram[SEGACD_ASIC_WRAM_SIZE / 2u];
static segacd_asic dev;
static int irqs;

static void on_irq(segacd_asic *asic, void *user)
{
    (void)asic;
    (*(int *)user)++;
}

static void put_word(uint32_t byte, uint16_t v) { wram[byte >> 1] = v; }

static void put_nibble(uint32_t n, uint8_t v)
{
    uint16_t *w = &wram[n >> 2];
    unsigned s = 12u - (n & 3u) * 4u;
    *w = (uint16_t)((*w & ~(0xFu << s)) | (unsigned)v << s);
}

static uint8_t get_nibble(uint32_t n) { return (uint8_t)((wram[n >> 2] >> (12u - (n & 3u) * 4u)) & 0xFu); }

typedef struct cfg {
    uint32_t map_byte;
    uint32_t image_byte;
    uint32_t vector_byte;
    int stamp_px;
    int screen_px;
    bool repeat;
    int vcells;
    int offset;
    int hdots;
    int vdots;
    int priority;
} cfg;

static cfg C;

static uint8_t stamps[16][32][32];
static uint16_t entries[256][256];
static uint8_t model[256][256];

typedef struct trace {
    int32_t x8;
    int32_t y8;
    int32_t dx;
    int32_t dy;
} trace;

static trace traces[256];

static void reset_all(void)
{
    memset(wram, 0, sizeof wram);
    memset(stamps, 0, sizeof stamps);
    memset(entries, 0, sizeof entries);
    memset(model, 0, sizeof model);
    irqs = 0;
    C = (cfg){0x10000, 0x18000, 0x1F000, 16, 256, false, 3, 0, 32, 32, 0};
    segacd_asic_init(&dev, wram, on_irq, &irqs);
}

static uint32_t stamp_nibble(int index, int sx, int sy)
{
    int cells = C.stamp_px / 8;
    return (uint32_t)index * 256 + (uint32_t)((sx / 8) * cells + sy / 8) * 64 + (uint32_t)(sy % 8) * 8 + (uint32_t)(sx % 8);
}

static void set_stamp(int slot, int index, uint8_t (*fn)(int, int))
{
    for (int sy = 0; sy < C.stamp_px; sy++) {
        for (int sx = 0; sx < C.stamp_px; sx++) {
            uint8_t v = fn(sx, sy);
            stamps[slot][sy][sx] = v;
            put_nibble(stamp_nibble(index, sx, sy), v);
        }
    }
}

static void set_entry(int mx, int my, uint16_t e)
{
    entries[my][mx] = e;
    int per_row = C.screen_px / C.stamp_px;
    put_word(C.map_byte + (uint32_t)(my * per_row + mx) * 2, e);
}

static uint32_t image_nibble(int px, int py)
{
    int col = px / 8;
    int row = py / 8;
    return C.image_byte * 2 + (uint32_t)(col * (C.vcells + 1) + row) * 64 + (uint32_t)(py % 8) * 8 + (uint32_t)(px % 8);
}

static uint8_t image_px(int px, int py)
{
    return get_nibble(image_nibble(px, py));
}

static void set_image_px(int px, int py, uint8_t v)
{
    put_nibble(image_nibble(px, py), v);
    model[py][px] = v;
}

static void set_trace(int line, int32_t x8, int32_t y8, int32_t dx, int32_t dy)
{
    traces[line] = (trace){x8, y8, dx, dy};
    uint32_t b = C.vector_byte + (uint32_t)line * 8;
    put_word(b, (uint16_t)x8);
    put_word(b + 2, (uint16_t)y8);
    put_word(b + 4, (uint16_t)dx);
    put_word(b + 6, (uint16_t)dy);
}

static int slot_of_index(int index);

static uint8_t source_pixel(int64_t fx, int64_t fy)
{
    int64_t span = (int64_t)C.screen_px << 11;
    int64_t wrap = (int64_t)1 << 24;
    fx = ((fx % wrap) + wrap) % wrap;
    fy = ((fy % wrap) + wrap) % wrap;
    if (C.repeat) {
        fx %= span;
        fy %= span;
    } else if (fx >= span || fy >= span) {
        return 0;
    }
    int px = (int)(fx >> 11);
    int py = (int)(fy >> 11);
    uint16_t e = entries[py / C.stamp_px][px / C.stamp_px];
    int index = e & 0x7FF;
    if (C.stamp_px == 32) {
        index &= ~3;
    }
    if (!index) {
        return 0;
    }
    int n = C.stamp_px;
    int u = px % n;
    int v = py % n;
    if (e & 0x8000) {
        u = n - 1 - u;
    }
    if (e & 0x4000) {
        u = n - 1 - u;
        v = n - 1 - v;
    }
    if (e & 0x2000) {
        int t = u;
        u = n - 1 - v;
        v = t;
    }
    return stamps[slot_of_index(index)][v][u];
}

static int slot_index[16];

static int slot_of_index(int index)
{
    for (int i = 0; i < 16; i++) {
        if (slot_index[i] == index) {
            return i;
        }
    }
    return 15;
}

static void run_model(void)
{
    int ox = C.offset & 7;
    int oy = (C.offset >> 3) & 7;
    for (int l = 0; l < C.vdots; l++) {
        for (int i = 0; i < C.hdots; i++) {
            int64_t fx = (int64_t)traces[l].x8 * 256 + (int64_t)i * traces[l].dx;
            int64_t fy = (int64_t)traces[l].y8 * 256 + (int64_t)i * traces[l].dy;
            uint8_t out = source_pixel(fx, fy);
            uint8_t in = model[l + oy][i + ox];
            if (C.priority == 1 && in) {
                out = in;
            } else if (C.priority == 2 && !out) {
                out = in;
            } else if (C.priority == 3) {
                out = in;
            }
            model[l + oy][i + ox] = out;
        }
    }
}

static void start(void)
{
    segacd_asic_set_memory_mode(&dev, (uint16_t)(C.priority << 3));
    uint16_t size = (uint16_t)((C.screen_px == 4096 ? 4 : 0) | (C.stamp_px == 32 ? 2 : 0) | (C.repeat ? 1 : 0));
    segacd_asic_write_reg(&dev, 0x58, size, SEGACD_ASIC_LOWER | SEGACD_ASIC_UPPER);
    segacd_asic_write_reg(&dev, 0x5A, (uint16_t)(C.map_byte >> 2), 3);
    segacd_asic_write_reg(&dev, 0x5C, (uint16_t)C.vcells, 3);
    segacd_asic_write_reg(&dev, 0x5E, (uint16_t)(C.image_byte >> 2), 3);
    segacd_asic_write_reg(&dev, 0x60, (uint16_t)C.offset, 3);
    segacd_asic_write_reg(&dev, 0x62, (uint16_t)C.hdots, 3);
    segacd_asic_write_reg(&dev, 0x64, (uint16_t)C.vdots, 3);
    segacd_asic_write_reg(&dev, 0x66, (uint16_t)(C.vector_byte >> 2), 3);
}

static void finish(void)
{
    segacd_asic_run(&dev, (uint32_t)C.hdots * 5 * (uint32_t)C.vdots);
}

static int mismatches(void)
{
    int bad = 0;
    int h = (C.vcells + 1) * 8;
    for (int py = 0; py < h && py < 256; py++) {
        for (int px = 0; px < C.hdots + 8; px++) {
            if (image_px(px, py) != model[py][px]) {
                bad++;
            }
        }
    }
    return bad;
}

static uint8_t pat_a(int u, int v)
{
    return (uint8_t)(((u + 3 * v) % 15) + 1);
}

static uint8_t pat_b(int u, int v)
{
    return (uint8_t)(((u * 7 + v) & 1) ? 9 : ((u ^ v) & 7));
}

static uint8_t pat_dot(int u, int v)
{
    return (u == 3 && v == 0) ? 5 : 0;
}

static uint8_t pat_ones(int u, int v)
{
    (void)u;
    (void)v;
    return 1;
}

static void two_stamps(void)
{
    slot_index[0] = 1;
    slot_index[1] = 2;
    set_stamp(0, 1, pat_a);
    set_stamp(1, 2, pat_b);
}

static void identity_lines(int lines, int32_t x0, int32_t y0)
{
    for (int l = 0; l < lines; l++) {
        set_trace(l, x0 * 8, (y0 + l) * 8, 0x800, 0);
    }
}

TEST(registers_round_trip_with_their_masks)
{
    reset_all();
    segacd_asic_write_reg(&dev, 0x58, 0xFFFF, SEGACD_ASIC_UPPER);
    CHECK_EQ(segacd_asic_read_reg(&dev, 0x58), 0);
    segacd_asic_write_reg(&dev, 0x58, 0xFFFF, SEGACD_ASIC_LOWER);
    CHECK_EQ(segacd_asic_read_reg(&dev, 0x58), 7);
    segacd_asic_write_reg(&dev, 0x5A, 0xFFFF, 3);
    CHECK_EQ(dev.map_base, 0x3FF80u);
    CHECK_EQ(segacd_asic_read_reg(&dev, 0x5A), 0xFF80);
    segacd_asic_write_reg(&dev, 0x5C, 0xFFFF, 3);
    CHECK_EQ(segacd_asic_read_reg(&dev, 0x5C), 0x1F);
    segacd_asic_write_reg(&dev, 0x5E, 0xFFFF, 3);
    CHECK_EQ(dev.image_base, 0x3FFE0u);
    CHECK_EQ(segacd_asic_read_reg(&dev, 0x5E), 0xFFF8);
    segacd_asic_write_reg(&dev, 0x60, 0xFFFF, 3);
    CHECK_EQ(segacd_asic_read_reg(&dev, 0x60), 0x3F);
    segacd_asic_write_reg(&dev, 0x62, 0xFFFF, 3);
    CHECK_EQ(segacd_asic_read_reg(&dev, 0x62), 0x1FF);
    segacd_asic_write_reg(&dev, 0x64, 0xFFFF, 3);
    CHECK_EQ(segacd_asic_read_reg(&dev, 0x64), 0xFF);
    CHECK(!dev.active);
    segacd_asic_set_memory_mode(&dev, 4);
    segacd_asic_write_reg(&dev, 0x66, 0xFFFF, 3);
    CHECK_EQ(dev.vector_base, 0x3FFF8u);
    CHECK_EQ(segacd_asic_read_reg(&dev, 0x66), 0xFFFE);
    CHECK(!dev.active);
    CHECK_EQ(segacd_asic_read_reg(&dev, 0x58) & 0x8000, 0);
    segacd_asic_set_memory_mode(&dev, 0);
    segacd_asic_write_reg(&dev, 0x66, 0x1000, 3);
    CHECK(dev.active);
    CHECK_EQ(segacd_asic_read_reg(&dev, 0x58), 0x8007);
    CHECK_EQ(segacd_asic_read_reg(&dev, 0x40), 0);
}

TEST(identity_trace_copies_the_stamp_map)
{
    reset_all();
    two_stamps();
    set_entry(0, 0, 1);
    set_entry(1, 0, 2);
    set_entry(0, 1, 2);
    set_entry(1, 1, 1);
    identity_lines(32, 0, 0);
    start();
    finish();
    run_model();
    CHECK_EQ(mismatches(), 0);
    CHECK_EQ(image_px(0, 0), pat_a(0, 0));
    CHECK_EQ(image_px(5, 7), pat_a(5, 7));
    CHECK_EQ(image_px(20, 3), pat_b(4, 3));
    CHECK_EQ(image_px(31, 31), pat_a(15, 15));
    CHECK_EQ(image_px(17, 18), pat_a(1, 2));
    CHECK_EQ(irqs, 1);
}

TEST(fractional_start_truncates_and_half_steps_scale_by_two)
{
    reset_all();
    two_stamps();
    set_entry(0, 0, 1);
    set_entry(1, 0, 2);
    for (int l = 0; l < 32; l++) {
        set_trace(l, 3, l * 4, 0x400, 0);
    }
    start();
    finish();
    run_model();
    CHECK_EQ(mismatches(), 0);
    for (int i = 0; i < 32; i++) {
        CHECK_EQ(image_px(i, 6), pat_a(i / 2, 3));
    }
}

TEST(map_rotation_turns_the_top_row_into_the_left_column)
{
    reset_all();
    slot_index[0] = 1;
    set_stamp(0, 1, pat_dot);
    set_entry(0, 0, 0x2001);
    C.hdots = 16;
    C.vdots = 16;
    identity_lines(16, 0, 0);
    start();
    finish();
    for (int v = 0; v < 16; v++) {
        for (int u = 0; u < 16; u++) {
            CHECK_EQ(image_px(u, v), (u == 0 && v == 12) ? 5 : 0);
        }
    }
}

TEST(each_rotation_and_flip_matches_the_model)
{
    static const uint16_t bits[] = {0x0000, 0x2000, 0x4000, 0x6000, 0x8000, 0xA000, 0xC000, 0xE000};
    for (size_t k = 0; k < sizeof bits / sizeof bits[0]; k++) {
        reset_all();
        two_stamps();
        set_entry(0, 0, (uint16_t)(bits[k] | 1));
        set_entry(1, 0, (uint16_t)(bits[(k + 3) % 8] | 2));
        identity_lines(16, 0, 0);
        C.vdots = 16;
        start();
        finish();
        run_model();
        CHECK_EQ(mismatches(), 0);
    }
    reset_all();
    slot_index[0] = 1;
    set_stamp(0, 1, pat_dot);
    set_entry(0, 0, 0x8001);
    C.hdots = 16;
    C.vdots = 1;
    identity_lines(1, 0, 0);
    start();
    finish();
    CHECK_EQ(image_px(12, 0), 5);
    CHECK_EQ(image_px(3, 0), 0);
}

TEST(a_vertical_trace_rotates_the_whole_screen)
{
    reset_all();
    two_stamps();
    set_entry(0, 0, 1);
    set_entry(0, 1, 2);
    for (int l = 0; l < 32; l++) {
        set_trace(l, l * 8, 0, 0, 0x800);
    }
    start();
    finish();
    run_model();
    CHECK_EQ(mismatches(), 0);
    CHECK_EQ(image_px(3, 5), pat_a(5, 3));
    CHECK_EQ(image_px(20, 2), pat_b(2, 4));
}

TEST(an_oblique_trace_with_negative_steps_matches_the_model)
{
    for (int rep = 0; rep < 2; rep++) {
        reset_all();
        two_stamps();
        for (int my = 0; my < 16; my++) {
            for (int mx = 0; mx < 16; mx++) {
                set_entry(mx, my, (uint16_t)((((mx + my) & 1) + 1) | (((mx * 3 + my) & 7) << 13)));
            }
        }
        C.repeat = rep;
        C.hdots = 48;
        C.vdots = 40;
        C.vcells = 4;
        for (int l = 0; l < 40; l++) {
            set_trace(l, 20 * 8 + l * 5, 30 * 8 - l * 7, 0x5A8 + l, -0x5A8 - 3 * l);
        }
        start();
        finish();
        run_model();
        CHECK_EQ(mismatches(), 0);
    }
}

TEST(repeat_wraps_the_screen_and_clipping_reads_zero)
{
    for (int rep = 0; rep < 2; rep++) {
        reset_all();
        two_stamps();
        set_entry(15, 0, 1);
        set_entry(0, 0, 2);
        set_entry(15, 15, 2);
        C.repeat = rep;
        C.vdots = 2;
        set_trace(0, 248 * 8, 0, 0x800, 0);
        set_trace(1, 248 * 8, -1 * 8, 0x800, 0);
        start();
        finish();
        run_model();
        CHECK_EQ(mismatches(), 0);
        CHECK_EQ(image_px(0, 0), pat_a(8, 0));
        CHECK_EQ(image_px(9, 0), rep ? pat_b(1, 0) : 0);
        CHECK_EQ(image_px(0, 1), rep ? pat_b(8, 15) : 0);
    }
}

TEST(priority_modes_choose_between_stamp_and_image)
{
    for (int pm = 0; pm < 4; pm++) {
        reset_all();
        slot_index[0] = 1;
        set_stamp(0, 1, pat_b);
        set_entry(0, 0, 1);
        C.priority = pm;
        C.hdots = 16;
        C.vdots = 16;
        for (int v = 0; v < 32; v++) {
            for (int u = 0; u < 24; u++) {
                set_image_px(u, v, (uint8_t)((u + v) % 3 ? 0 : 6));
            }
        }
        identity_lines(16, 0, 0);
        start();
        finish();
        run_model();
        CHECK_EQ(mismatches(), 0);
        uint8_t s = pat_b(0, 0);
        uint8_t z = pat_b(1, 0);
        CHECK_EQ(s, 0);
        CHECK(z != 0);
        CHECK_EQ(image_px(0, 0), pm == 0 ? 0 : 6);
        CHECK_EQ(image_px(1, 0), pm == 3 ? 0 : z);
        CHECK_EQ(image_px(2, 1), pm == 0 || pm == 2 ? pat_b(2, 1) : 6);
    }
}

TEST(stamp_index_zero_is_transparent)
{
    reset_all();
    slot_index[0] = 0;
    set_stamp(0, 0, pat_ones);
    slot_index[1] = 1;
    set_stamp(1, 1, pat_ones);
    set_entry(0, 0, 0xE000);
    set_entry(1, 0, 1);
    C.vdots = 4;
    identity_lines(4, 0, 0);
    start();
    finish();
    for (int u = 0; u < 32; u++) {
        CHECK_EQ(image_px(u, 2), u < 16 ? 0 : 1);
    }
}

TEST(stamps_of_32_pixels_ignore_the_low_index_bits)
{
    reset_all();
    C.stamp_px = 32;
    slot_index[0] = 4;
    set_stamp(0, 4, pat_a);
    slot_index[1] = 8;
    set_stamp(1, 8, pat_b);
    set_entry(0, 0, 0x2005);
    set_entry(1, 0, 0x800B);
    C.hdots = 64;
    C.vcells = 3;
    identity_lines(32, 0, 0);
    start();
    finish();
    run_model();
    CHECK_EQ(mismatches(), 0);
    CHECK_EQ(image_px(40, 5), pat_b(31 - 8, 5));
    CHECK_EQ(image_px(0, 31), pat_a(0, 0));
}

TEST(the_16x16_screen_reaches_far_stamps)
{
    reset_all();
    C.map_byte = 0x20000;
    C.screen_px = 4096;
    two_stamps();
    set_entry(62, 100, 1);
    set_entry(63, 100, 2);
    set_entry(0, 0, 2);
    C.vdots = 16;
    identity_lines(16, 62 * 16, 100 * 16);
    start();
    finish();
    run_model();
    CHECK_EQ(mismatches(), 0);
    CHECK_EQ(image_px(3, 4), pat_a(3, 4));
    CHECK_EQ(image_px(19, 4), pat_b(3, 4));

    reset_all();
    C.map_byte = 0x08000;
    C.screen_px = 4096;
    C.stamp_px = 32;
    C.repeat = true;
    slot_index[0] = 4;
    set_stamp(0, 4, pat_a);
    set_entry(127, 127, 4);
    C.vdots = 8;
    for (int l = 0; l < 8; l++) {
        set_trace(l, -8 * 8, (-8 + l) * 8, 0x800, 0);
    }
    start();
    finish();
    run_model();
    CHECK_EQ(mismatches(), 0);
    CHECK_EQ(image_px(2, 3), pat_a(26, 27));
    CHECK_EQ(image_px(9, 3), 0);
}

TEST(map_base_keeps_only_the_aligned_bits)
{
    reset_all();
    two_stamps();
    set_entry(0, 0, 1);
    C.vdots = 1;
    identity_lines(1, 0, 0);
    uint32_t real = C.map_byte;
    C.map_byte = real + 0x1E0;
    start();
    C.map_byte = real;
    CHECK_EQ(dev.map_addr, real >> 1);
    finish();
    CHECK_EQ(image_px(4, 0), pat_a(4, 0));
}

TEST(the_offset_register_shifts_the_image_start)
{
    reset_all();
    two_stamps();
    set_entry(0, 0, 1);
    set_entry(1, 0, 2);
    C.offset = 3 | (5 << 3);
    C.hdots = 20;
    C.vdots = 12;
    identity_lines(12, 0, 0);
    start();
    finish();
    run_model();
    CHECK_EQ(mismatches(), 0);
    CHECK_EQ(image_px(3, 5), pat_a(0, 0));
    CHECK_EQ(image_px(2, 5), 0);
    CHECK_EQ(image_px(22, 16), pat_b(3, 11));
}

TEST(busy_and_interrupt_follow_five_clocks_per_dot)
{
    reset_all();
    two_stamps();
    set_entry(0, 0, 1);
    C.hdots = 10;
    C.vdots = 3;
    identity_lines(3, 0, 0);
    start();
    CHECK(segacd_asic_read_reg(&dev, 0x58) & 0x8000);
    CHECK_EQ(segacd_asic_next(&dev), 50);
    segacd_asic_run(&dev, 24);
    CHECK_EQ(image_px(3, 0), pat_a(3, 0));
    CHECK_EQ(image_px(4, 0), 0);
    segacd_asic_run(&dev, 1);
    CHECK_EQ(image_px(4, 0), pat_a(4, 0));
    CHECK_EQ(image_px(5, 0), 0);
    segacd_asic_run(&dev, 24);
    CHECK_EQ(image_px(8, 0), pat_a(8, 0));
    CHECK_EQ(image_px(9, 0), 0);
    CHECK_EQ(segacd_asic_next(&dev), 1);
    segacd_asic_run(&dev, 1);
    CHECK_EQ(image_px(9, 0), pat_a(9, 0));
    CHECK_EQ(image_px(0, 1), 0);
    CHECK_EQ(segacd_asic_next(&dev), 50);
    segacd_asic_run(&dev, 99);
    CHECK_EQ(image_px(9, 1), pat_a(9, 1));
    CHECK_EQ(image_px(8, 2), pat_a(8, 2));
    CHECK_EQ(image_px(9, 2), 0);
    CHECK(dev.active);
    CHECK_EQ(irqs, 0);
    CHECK_EQ(segacd_asic_next(&dev), 1);
    segacd_asic_run(&dev, 1);
    CHECK_EQ(image_px(9, 2), pat_a(9, 2));
    CHECK(!dev.active);
    CHECK_EQ(segacd_asic_read_reg(&dev, 0x58) & 0x8000, 0);
    CHECK_EQ(irqs, 1);
    CHECK_EQ(segacd_asic_next(&dev), 0);
    segacd_asic_run(&dev, 1000);
    CHECK_EQ(irqs, 1);
}

static void tiled_stamp_map(void)
{
    slot_index[0] = 1;
    set_stamp(0, 1, pat_a);
    for (int my = 0; my < 16; my++) {
        for (int mx = 0; mx < 16; mx++) {
            set_entry(mx, my, 1);
        }
    }
}

TEST(a_stamp_write_between_two_dots_reaches_only_the_later_dots)
{
    static const int ks[] = {0, 10, 30};
    for (size_t t = 0; t < sizeof ks / sizeof ks[0]; t++) {
        int k = ks[t];
        reset_all();
        C.hdots = 32;
        C.vdots = 4;
        tiled_stamp_map();
        identity_lines(4, 0, 0);
        start();
        uint32_t line = 1;
        uint32_t period = 5u * (uint32_t)C.hdots;
        segacd_asic_run(&dev, line * period + 5u * (uint32_t)(k + 1));
        CHECK_EQ(image_px(k, 1), pat_a(k % 16, 1));
        CHECK_EQ(image_px(k + 1, 1), 0);
        for (int sy = 0; sy < 16; sy++) {
            for (int sx = 0; sx < 16; sx++) {
                put_nibble(stamp_nibble(1, sx, sy), pat_b(sx, sy));
            }
        }
        segacd_asic_run(&dev, 4u * period);
        CHECK(!dev.active);
        CHECK_EQ(irqs, 1);
        int bad = 0;
        for (int y = 0; y < 4; y++) {
            for (int x = 0; x < 32; x++) {
                bool late = y > 1 || (y == 1 && x > k);
                uint8_t want = late ? pat_b(x % 16, y % 16) : pat_a(x % 16, y % 16);
                if (image_px(x, y) != want) {
                    bad++;
                }
            }
        }
        CHECK_EQ(bad, 0);
    }
}

TEST(a_trace_vector_write_reaches_only_lines_whose_vector_read_is_later)
{
    static const uint32_t offs[] = {0, 1};
    for (size_t t = 0; t < sizeof offs / sizeof offs[0]; t++) {
        reset_all();
        C.hdots = 16;
        C.vdots = 4;
        tiled_stamp_map();
        identity_lines(4, 0, 0);
        start();
        uint32_t period = 5u * (uint32_t)C.hdots;
        segacd_asic_run(&dev, 2u * period - offs[t]);
        for (int l = 0; l < 4; l++) {
            set_trace(l, 0, (l + 5) * 8, 0x800, 0);
        }
        segacd_asic_run(&dev, 4u * period);
        CHECK(!dev.active);
        int first_new = offs[t] ? 2 : 3;
        int bad = 0;
        for (int y = 0; y < 4; y++) {
            int sy = y >= first_new ? y + 5 : y;
            for (int x = 0; x < 16; x++) {
                if (image_px(x, y) != pat_a(x, sy % 16)) {
                    bad++;
                }
            }
        }
        CHECK_EQ(bad, 0);
    }
}

TEST(a_trace_vector_write_after_the_start_misses_the_first_line)
{
    reset_all();
    C.hdots = 8;
    C.vdots = 2;
    tiled_stamp_map();
    identity_lines(2, 0, 0);
    start();
    set_trace(0, 0, 9 * 8, 0x800, 0);
    set_trace(1, 0, 9 * 8, 0x800, 0);
    segacd_asic_run(&dev, 5u * 8u * 2u);
    CHECK_EQ(irqs, 1);
    for (int x = 0; x < 8; x++) {
        CHECK_EQ(image_px(x, 0), pat_a(x, 0));
        CHECK_EQ(image_px(x, 1), pat_a(x, 9));
    }
}

TEST(zero_v_dots_renders_256_lines)
{
    reset_all();
    C.hdots = 1;
    C.vdots = 0;
    C.vcells = 31;
    start();
    segacd_asic_run(&dev, 5 * 255);
    CHECK(dev.active);
    segacd_asic_run(&dev, 5);
    CHECK(!dev.active);
    CHECK_EQ(irqs, 1);
}

TEST(one_megabit_mode_never_starts)
{
    reset_all();
    segacd_asic_set_memory_mode(&dev, 4 | (1 << 3));
    CHECK(dev.mode_1m);
    CHECK_EQ(dev.priority, 1);
    segacd_asic_write_reg(&dev, 0x62, 4, 3);
    segacd_asic_write_reg(&dev, 0x64, 1, 3);
    segacd_asic_write_reg(&dev, 0x66, 0x7C00, 3);
    CHECK(!dev.active);
    segacd_asic_run(&dev, 1000);
    CHECK_EQ(irqs, 0);
}